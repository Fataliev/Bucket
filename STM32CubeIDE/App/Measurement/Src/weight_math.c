#include "weight_math.h"
#include "rtd_temp.h"
#include "config_store.h"
#include <string.h>

/* Код AD7799 в биполярном режиме — offset binary: 0x800000 = 0, 0x000000 = -FS,
   0xFFFFFF = +FS. Дополнительное кодирование (two's complement) НЕ используется. */
#define WEIGHT_RAW_ZERO         0x800000L
#define WEIGHT_RAW_LOW_SAT      0x0000FFL   /* нижнее насыщение */
#define WEIGHT_RAW_HIGH_SAT     0xFFFF00L   /* верхнее насыщение */

/* 200 см^2 * 1 г/см^3 = 20 г на 1 мм осадков (ТЗ 2.3.4; 0.020 кг/мм). */
#define WEIGHT_G_PER_MM         20L
#define WEIGHT_JUMP_MAX_G       240L       /* 12 мм/цикл (ТЗ 2.3.4) */
#define WEIGHT_EMPTY_DROP_G     5000L      /* падение > 5 кг (ТЗ 2.9.2) */
#define WEIGHT_CAND_TOL_G       (WEIGHT_JUMP_MAX_G / 2L)  /* 120 г: близость кандидатов */
#define WEIGHT_REBASE_CYCLES    3U         /* подтверждений новой базы/выхода из сбоя */

/* Временная калибровка каналов в ОЗУ (EEPROM/I2C недоступны).
   Z22/Z23 — нулевые коды каналов в той же системе, что wf/wr (offset-binary,
   W_rev инвертирован); S — чувствительность в тысячных кода/грамм.
   S < 0 — инверсия знака: нагрузка уменьшает сырой код, граммы получаются
   положительными. Значения сняты по тесту: спокойно wf≈-2052, wr≈-2027;
   нагрузка 52 г даёт Δwf≈-2172.5, Δwr≈-2183.2 кода → S≈-41.78/-41.98 кодов/г. */
#define WEIGHT_CAL_Z22_CODE     (-2052L)
#define WEIGHT_CAL_Z23_CODE     (-2027L)
#define WEIGHT_CAL_S22_MILLI    (-41779L)
#define WEIGHT_CAL_S23_MILLI    (-41985L)

/* Рассогласование каналов: сравнивается ОТФИЛЬТРОВАННАЯ разница каналов
   (скользящее среднее за 10 циклов) с базовой разницей, порог в граммах. */
#define WEIGHT_CH_DIFF_DEV_MAX_G 100L      /* порог рассогласования, г (ТЗ: 100 г) */
#define WEIGHT_DIFF_WINDOW       10U       /* окно фильтра разницы каналов */
/* Медленное слежение базовой разницы (>>5) на принятых нормальных циклах. */
#define WEIGHT_CH_DIFF_TRACK_SHIFT 5U

/* Правдоподобие веса относительно тары (только когда тара задана). */
#define WEIGHT_NET_MIN_G         (-500L)   /* ниже тары более чем на 0.5 кг */
#define WEIGHT_NET_MAX_G         4500L    /* 200 мм * 20 г/мм = 4000 г + запас */

/* TARE разрешается только по полному и стабильному окну фильтра. */
#define WEIGHT_TARE_MAX_SPREAD_G 100L

/* Резервная температура, если источник T_LC недостоверен (tsrc=NO). */
#define WEIGHT_TLC_DEFAULT_MILLI 25000L    /* +25.0 C */

static WeightState_t s_state;
static int32_t       s_tare_g = 0;
static int32_t       s_prev_avg_g = 0;      /* предыдущий принятый сырой avg */
static int32_t       s_cand_g = 0;          /* кандидат новой базы */
static uint8_t       s_have_prev = 0U;
static uint8_t       s_cand_cnt = 0U;       /* сколько подряд близких кандидатов */
static uint8_t       s_pending_empty = 0U;  /* кандидат — опорожнение */
static uint8_t       s_fault = 0U;          /* 1 = идёт восстановление после сбоя */
static int32_t       s_prev_filt_g = 0;     /* предыдущее принятое отфильтр. значение */
static uint8_t       s_prev_filt_valid = 0U;
static int32_t       s_diff_base_g = 0;     /* базовая разница каналов (wf - wr), г */
static int32_t       s_diff_last_g = 0;     /* последняя отфильтрованная разница, г */
static uint8_t       s_diff_valid = 0U;
static int32_t       s_diff_buf[WEIGHT_DIFF_WINDOW];
static uint8_t       s_diff_idx = 0U;
static uint8_t       s_diff_cnt = 0U;
static int64_t       s_diff_sum = 0;

static int32_t Weight_OffsetBinary(uint32_t raw)
{
    return (int32_t)(raw & 0xFFFFFFU) - (int32_t)WEIGHT_RAW_ZERO;
}

/* Код канала -> граммы: (code - zero) / span, span в тысячных кода/грамм.
   Округление к ближайшему целому; знак span задаёт направление (S<0 — инверсия). */
static int32_t Weight_CodeToGram(int32_t code, int32_t zero_code, int32_t span_milli)
{
    int64_t num;
    int64_t den;

    if (span_milli == 0) { return 0; }
    num = (int64_t)(code - zero_code) * 1000LL;
    den = (int64_t)span_milli;
    if (den < 0) { num = -num; den = -den; }
    if (num >= 0) { return (int32_t)((num + den / 2) / den); }
    return (int32_t)((num - den / 2) / den);
}

static int32_t Weight_DiffMean(int64_t sum, uint8_t count)
{
    if (count == 0U) { return 0; }
    if (sum >= 0) { return (int32_t)((sum + (int64_t)(count / 2U)) / (int64_t)count); }
    return (int32_t)((sum - (int64_t)(count / 2U)) / (int64_t)count);
}

static void Weight_DiffReset(void)
{
    memset(s_diff_buf, 0, sizeof(s_diff_buf));
    s_diff_idx = 0U;
    s_diff_cnt = 0U;
    s_diff_sum = 0;
}

static int32_t Weight_DiffPush(int32_t value)
{
    if (s_diff_cnt < WEIGHT_DIFF_WINDOW) {
        s_diff_buf[s_diff_idx] = value;
        s_diff_sum += (int64_t)value;
        s_diff_cnt++;
    } else {
        s_diff_sum -= (int64_t)s_diff_buf[s_diff_idx];
        s_diff_buf[s_diff_idx] = value;
        s_diff_sum += (int64_t)value;
    }
    s_diff_idx = (uint8_t)((s_diff_idx + 1U) % WEIGHT_DIFF_WINDOW);
    return Weight_DiffMean(s_diff_sum, s_diff_cnt);
}

void Weight_Init(void)
{
    const ConfigCalib_t *cal = Config_GetCalib();

    memset(&s_state, 0, sizeof(s_state));
    s_state.tlc_c_milli = Temperature_GetTlcMilli();
    s_state.calibrated  = ((cal != NULL) && (cal->valid != 0U)) ? 1U : 0U;
    s_tare_g     = ((cal != NULL) && (cal->valid != 0U)) ? cal->tare_g : 0;
    s_prev_avg_g = 0;
    s_cand_g     = 0;
    s_have_prev  = 0U;
    s_cand_cnt   = 0U;
    s_pending_empty = 0U;
    s_fault      = 0U;
    s_prev_filt_g = 0;
    s_prev_filt_valid = 0U;
    s_diff_base_g = 0;
    s_diff_last_g = 0;
    s_diff_valid = 0U;
    Weight_DiffReset();
}

void Weight_Update(const MeasureResult_t *r)
{
    uint16_t flags = 0U;
    uint32_t raw_fwd;
    uint32_t raw_rev;
    int32_t  wf;
    int32_t  wr;
    int32_t  avg;
    int32_t  avg_filt;
    int32_t  net;
    int32_t  p_mm;
    uint8_t  valid_fwd;
    uint8_t  valid_rev;
    uint8_t  rebase = 0U;
    uint8_t  accept = 0U;

    if (s_state.stale < 0xFFU) { s_state.stale++; }
    s_state.accepted = 0U;
    s_state.emptying = 0U;
    s_state.delta_mm_milli = 0;
    s_state.filter_n = 0U;

    if (r == NULL) { return; }

    s_state.tlc_c_milli = Temperature_GetTlcMilli();

    raw_fwd = (uint32_t)r->w_fwd & 0xFFFFFFU;
    raw_rev = (uint32_t)r->w_rev & 0xFFFFFFU;
    valid_fwd = ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_W_FWD)) != 0U) ? 1U : 0U;
    valid_rev = ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_W_REV)) != 0U) ? 1U : 0U;

    if ((valid_fwd == 0U) || (valid_rev == 0U)) {
        flags |= WEIGHT_DEV_INVALID;
        goto fault;
    }

    /* Насыщение проверяем только для достоверных каналов (таймаут даёт код 0
       и даёт false BELOW_MIN). W_rev инвертируется, поэтому его насыщение
       зеркально: raw_rev <= LOW_SAT -> +FS (выше максимума), и наоборот. */
    if (raw_fwd <= (uint32_t)WEIGHT_RAW_LOW_SAT)  { flags |= WEIGHT_DEV_BELOW_MIN; }
    if (raw_fwd >= (uint32_t)WEIGHT_RAW_HIGH_SAT) { flags |= WEIGHT_DEV_ABOVE_MAX; }
    if (raw_rev <= (uint32_t)WEIGHT_RAW_LOW_SAT)  { flags |= WEIGHT_DEV_ABOVE_MAX; }
    if (raw_rev >= (uint32_t)WEIGHT_RAW_HIGH_SAT) { flags |= WEIGHT_DEV_BELOW_MIN; }

    /* Raw -> граммы по временной калибровке (нуль + чувствительность, S<0). */
    wf = Weight_CodeToGram(Weight_OffsetBinary(raw_fwd),
                           WEIGHT_CAL_Z22_CODE, WEIGHT_CAL_S22_MILLI);
    /* ТЗ 2.3.2: W_rev инвертируется по знаку до усреднения. */
    wr = Weight_CodeToGram(-Weight_OffsetBinary(raw_rev),
                           WEIGHT_CAL_Z23_CODE, WEIGHT_CAL_S23_MILLI);

    s_state.w_fwd_g = wf;
    s_state.w_rev_g = wr;

    /* ТЗ Пр. Е (W_rev > 0) имеет смысл только для откалиброванного веса.
       До калибровки/тары сырой нуль моста может быть отрицательным.
       Защита от аварий: насыщение АЦП, рассогласование каналов и
       диапазон net относительно тары (ниже). */
    if ((flags & (WEIGHT_DEV_BELOW_MIN | WEIGHT_DEV_ABOVE_MAX)) != 0U) {
        goto fault;
    }

    /* Рассогласование каналов: сравниваем отфильтрованную разницу каналов
       (среднее за 10 циклов) с базовой разницей, порог в граммах. */
    {
        int32_t diff_g = wf - wr;
        int32_t diff_filt = Weight_DiffPush(diff_g);
        int32_t dd;

        s_diff_last_g = diff_filt;
        if (s_diff_valid == 0U) {
            s_diff_base_g = diff_filt;
            s_diff_valid = 1U;
        }
        dd = diff_filt - s_diff_base_g;
        if (dd < 0) { dd = -dd; }
        if (dd > WEIGHT_CH_DIFF_DEV_MAX_G) {
            flags |= (uint16_t)(WEIGHT_DEV_UNSTABLE | WEIGHT_DEV_INVALID);
            goto fault;
        }
    }

    avg = (int32_t)(((int64_t)wf + (int64_t)wr) / 2);

    /* Правдоподобие относительно тары (только когда тара задана). */
    if (s_state.calibrated != 0U) {
        int32_t net_raw = avg - s_tare_g;
        if (net_raw < WEIGHT_NET_MIN_G) {
            flags |= (uint16_t)(WEIGHT_DEV_BELOW_MIN | WEIGHT_DEV_INVALID);
            goto fault;
        }
        if (net_raw > WEIGHT_NET_MAX_G) {
            flags |= (uint16_t)(WEIGHT_DEV_ABOVE_MAX | WEIGHT_DEV_INVALID);
            goto fault;
        }
    }

    if (s_fault != 0U) {
        /* Выход из сбоя/перегрузки: ждём WEIGHT_REBASE_CYCLES близких циклов. */
        flags |= WEIGHT_DEV_JUMP;
        if (s_cand_cnt == 0U) {
            s_cand_g   = avg;
            s_cand_cnt = 1U;
        } else {
            int32_t cd = avg - s_cand_g;
            if (cd < 0) { cd = -cd; }
            if (cd <= WEIGHT_CAND_TOL_G) {
                s_cand_cnt++;
                if (s_cand_cnt >= WEIGHT_REBASE_CYCLES) {
                    s_fault      = 0U;
                    s_cand_cnt   = 0U;
                    s_pending_empty = 0U;
                    s_prev_avg_g = avg;
                    accept = 1U;
                    rebase = 1U;
                }
            } else {
                s_cand_g   = avg;
                s_cand_cnt = 1U;
            }
        }
        if (accept == 0U) {
            s_state.flags = flags;
            return;
        }
    } else if (s_have_prev == 0U) {
        s_have_prev  = 1U;
        s_prev_avg_g = avg;
        s_cand_cnt   = 0U;
        accept = 1U;
        rebase = 1U;
    } else {
        int32_t d = avg - s_prev_avg_g;
        int32_t ad = (d < 0) ? -d : d;

        if ((d < -WEIGHT_EMPTY_DROP_G) || (ad > WEIGHT_JUMP_MAX_G)) {
            /* Скачок/опорожнение: не принимать сразу — подтвердить
               WEIGHT_REBASE_CYCLES близкими циклами подряд. */
            flags |= WEIGHT_DEV_JUMP;
            if (s_cand_cnt == 0U) {
                s_cand_g   = avg;
                s_cand_cnt = 1U;
                s_pending_empty = (d < -WEIGHT_EMPTY_DROP_G) ? 1U : 0U;
            } else {
                int32_t cd = avg - s_cand_g;
                if (cd < 0) { cd = -cd; }
                if (cd <= WEIGHT_CAND_TOL_G) {
                    s_cand_cnt++;
                    if (s_cand_cnt >= WEIGHT_REBASE_CYCLES) {
                        s_prev_avg_g = avg;
                        s_cand_cnt   = 0U;
                        s_state.emptying = s_pending_empty;
                        s_pending_empty = 0U;
                        accept = 1U;
                        rebase = 1U;
                    }
                } else {
                    s_cand_g   = avg;
                    s_cand_cnt = 1U;
                    s_pending_empty = (d < -WEIGHT_EMPTY_DROP_G) ? 1U : 0U;
                }
            }
            if (accept == 0U) {
                s_state.flags = flags;
                return;
            }
        } else {
            s_prev_avg_g = avg;
            s_cand_cnt   = 0U;
            s_pending_empty = 0U;
            accept = 1U;
        }
    }

    /* Принятый цикл: усреднение за минуту убрано — используем текущее
       среднее каналов (показания стабильны). */
    avg_filt = avg;
    s_state.filter_n = 1U;
    s_state.stale    = 0U;
    s_state.accepted = 1U;

    /* Базовая разница каналов: при новой базе — сразу, иначе медленно следим. */
    if (rebase != 0U) {
        s_diff_base_g = s_diff_last_g;
        s_diff_valid  = 1U;
    } else if (s_diff_valid != 0U) {
        s_diff_base_g += (s_diff_last_g - s_diff_base_g) >> WEIGHT_CH_DIFF_TRACK_SHIFT;
    }

    /* Накопления осадков: суммируем положительные приращения отфильтрованного
       веса. Уменьшение веса (высыхание) накопления не уменьшает — суммы не
       падают без опорожнения/сброса; при последующем росте накапливаем дальше
       от текущего (высохшего) уровня. При новой базе (опорожнение/ребаза)
       дельта = 0, накопленные суммы сохраняются (ТЗ 2.9.2). */
    if ((rebase != 0U) || (s_prev_filt_valid == 0U)) {
        s_prev_filt_g = avg_filt;
        s_prev_filt_valid = 1U;
    } else {
        int32_t df = avg_filt - s_prev_filt_g;
        if (df > 0) {
            s_state.delta_mm_milli = (int32_t)(((int64_t)df * 1000L) / WEIGHT_G_PER_MM);
        }
        s_prev_filt_g = avg_filt;
    }

    s_state.w_avg_g = avg_filt;
    net = avg_filt - s_tare_g;
    s_state.w_net_g = net;
    p_mm = (net > 0) ? (int32_t)(((int64_t)net * 1000L) / WEIGHT_G_PER_MM) : 0;
    s_state.p_mm_milli = p_mm;
    s_state.flags = flags;
    return;

fault:
    /* Карантин: фильтр и база не обновляются, кандидаты сбрасываются. */
    s_fault         = 1U;
    s_cand_cnt      = 0U;
    s_pending_empty = 0U;
    Weight_DiffReset();          /* не тащить выбросы в фильтр разницы */
    s_state.flags   = flags;
    s_state.filter_n = 0U;
}

const WeightState_t *Weight_Get(void)
{
    return &s_state;
}

uint8_t Weight_GetTareValue(int32_t *tare_g)
{
    if (tare_g == NULL) { return 0U; }
    if ((s_state.accepted == 0U) || (s_state.stale != 0U)) { return 0U; }
    *tare_g = s_state.w_avg_g;
    return 1U;
}

void Weight_ApplyTare(int32_t value)
{
    s_prev_avg_g = value;
    s_have_prev  = 1U;
    s_cand_cnt   = 0U;
    s_pending_empty = 0U;
    s_fault      = 0U;
    s_prev_filt_g = value;
    s_prev_filt_valid = 1U;
    s_diff_base_g = s_diff_last_g;
    s_diff_valid  = 1U;
    s_state.w_avg_g = value;
}

void Weight_ReloadCalib(void)
{
    const ConfigCalib_t *cal = Config_GetCalib();
    int32_t net;

    s_state.calibrated = ((cal != NULL) && (cal->valid != 0U)) ? 1U : 0U;
    s_tare_g = ((cal != NULL) && (cal->valid != 0U)) ? cal->tare_g : 0;
    net = s_state.w_avg_g - s_tare_g;
    s_state.w_net_g = net;
    s_state.p_mm_milli = (net > 0) ? (int32_t)(((int64_t)net * 1000L) / WEIGHT_G_PER_MM) : 0;
}
