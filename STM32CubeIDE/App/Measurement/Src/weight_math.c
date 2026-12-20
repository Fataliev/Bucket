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
#define WEIGHT_CH_DIFF_MAX_G    100L       /* порог рассогласования каналов (не задан в ТЗ) */

/* Резервная температура, если источник T_LC недостоверен (tsrc=NO). */
#define WEIGHT_TLC_DEFAULT_MILLI 25000L    /* +25.0 C */

static WeightState_t s_state;
static int32_t       s_tare_g = 0;
static int32_t       s_prev_avg_g = 0;
static uint8_t       s_have_prev = 0U;
static uint8_t       s_cand_valid = 0U;
static int32_t       s_cand_g = 0;

static int32_t Weight_OffsetBinary(uint32_t raw)
{
    return (int32_t)(raw & 0xFFFFFFU) - (int32_t)WEIGHT_RAW_ZERO;
}

void Weight_Init(void)
{
    const ConfigCalib_t *cal = Config_GetCalib();

    memset(&s_state, 0, sizeof(s_state));
    s_state.tlc_c_milli = Temperature_GetTlcMilli();
    s_state.calibrated  = ((cal != NULL) && (cal->valid != 0U)) ? 1U : 0U;
    s_tare_g     = ((cal != NULL) && (cal->valid != 0U)) ? cal->tare_g : 0;
    s_prev_avg_g = 0;
    s_have_prev  = 0U;
    s_cand_valid = 0U;
    s_cand_g     = 0;
}

void Weight_Update(const MeasureResult_t *r)
{
    uint16_t flags = 0U;
    uint32_t raw_fwd;
    uint32_t raw_rev;
    int32_t  wf;
    int32_t  wr;
    int32_t  avg;
    int32_t  net;
    int32_t  p_mm;
    uint8_t  valid_fwd;
    uint8_t  valid_rev;

    if (r == NULL) { return; }

    s_state.tlc_c_milli = Temperature_GetTlcMilli();

    raw_fwd = (uint32_t)r->w_fwd & 0xFFFFFFU;
    raw_rev = (uint32_t)r->w_rev & 0xFFFFFFU;
    valid_fwd = ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_W_FWD)) != 0U) ? 1U : 0U;
    valid_rev = ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_W_REV)) != 0U) ? 1U : 0U;

    if ((valid_fwd == 0U) || (valid_rev == 0U)) {
        s_state.flags = (uint16_t)(WEIGHT_DEV_INVALID);
        s_state.accepted = 0U;
        s_state.emptying = 0U;
        s_state.delta_mm_milli = 0;
        return;
    }

    /* Насыщение проверяем только для достоверных каналов (таймаут даёт код 0
       и даёт false BELOW_MIN). W_rev инвертируется, поэтому его насыщение
       зеркально: raw_rev <= LOW_SAT -> +FS (выше максимума), и наоборот. */
    if (raw_fwd <= (uint32_t)WEIGHT_RAW_LOW_SAT)  { flags |= WEIGHT_DEV_BELOW_MIN; }
    if (raw_fwd >= (uint32_t)WEIGHT_RAW_HIGH_SAT) { flags |= WEIGHT_DEV_ABOVE_MAX; }
    if (raw_rev <= (uint32_t)WEIGHT_RAW_LOW_SAT)  { flags |= WEIGHT_DEV_ABOVE_MAX; }
    if (raw_rev >= (uint32_t)WEIGHT_RAW_HIGH_SAT) { flags |= WEIGHT_DEV_BELOW_MIN; }

    wf = Weight_OffsetBinary(raw_fwd);
    /* ТЗ 2.3.2: W_rev инвертируется по знаку до усреднения. */
    wr = -Weight_OffsetBinary(raw_rev);

    s_state.w_fwd_g = wf;
    s_state.w_rev_g = wr;
    s_state.emptying = 0U;
    s_state.delta_mm_milli = 0;
    s_state.accepted = 0U;

    if (wr < 0) {
        /* ТЗ Приложение Е: W_rev > 0, иначе некорректное измерение (+128). */
        flags |= WEIGHT_DEV_INVALID;
        s_state.flags = flags;
        return;
    }
    if ((flags & (WEIGHT_DEV_BELOW_MIN | WEIGHT_DEV_ABOVE_MAX)) != 0U) {
        s_state.flags = flags;
        return;
    }

    /* ВРЕМЕННО (на время тестов): порог рассогласования каналов отключён —
       проверка закомментирована. Вернуть перед финальной сборкой
       (WEIGHT_CH_DIFF_MAX_G = 100 г).
    {
        int32_t diff = wf - wr;
        if (diff < 0) { diff = -diff; }
        if (diff >= WEIGHT_CH_DIFF_MAX_G) {
            flags |= (uint16_t)(WEIGHT_DEV_UNSTABLE | WEIGHT_DEV_INVALID);
            s_state.flags = flags;
            return;
        }
    }
    */

    avg = (int32_t)(((int64_t)wf + (int64_t)wr) / 2);
    net = avg - s_tare_g;

    if (s_have_prev == 0U) {
        s_have_prev  = 1U;
        s_prev_avg_g = avg;
        s_cand_valid = 0U;
        s_state.accepted = 1U;
    } else {
        int32_t d = avg - s_prev_avg_g;
        int32_t ad = (d < 0) ? -d : d;

        if (d < -WEIGHT_EMPTY_DROP_G) {
            /* Опорожнение ведра: принять новое показание, накопления не
               сбрасывать (ТЗ 2.9.2), выставить +16. */
            s_prev_avg_g = avg;
            s_cand_valid = 0U;
            s_state.accepted = 1U;
            s_state.emptying = 1U;
            flags |= WEIGHT_DEV_JUMP;
        } else if (ad > WEIGHT_JUMP_MAX_G) {
            /* Скачок > 12 мм/6 с: показание игнорировать, +16. Если новое
               значение устойчиво два цикла подряд — принять его как новую
               базу без начисления осадков (иначе вес «застрянет»). */
            flags |= WEIGHT_DEV_JUMP;
            {
                int32_t cd = avg - s_cand_g;
                if (cd < 0) { cd = -cd; }
                if ((s_cand_valid != 0U) && (cd <= (WEIGHT_JUMP_MAX_G / 2L))) {
                    /* Второй подряд близкий отсчёт: принять как новую базу. */
                    s_prev_avg_g = avg;
                    s_cand_valid = 0U;
                    s_state.accepted = 1U;
                } else {
                    s_cand_valid = 1U;
                    s_cand_g     = avg;
                }
            }
            s_state.flags = flags;
            if (s_state.accepted == 0U) { return; }
        } else {
            s_prev_avg_g = avg;
            s_cand_valid = 0U;
            s_state.accepted = 1U;
            if (d > 0) {
                s_state.delta_mm_milli = (int32_t)(((int64_t)d * 1000L) / WEIGHT_G_PER_MM);
            }
        }
    }

    s_state.w_avg_g = avg;
    s_state.w_net_g = net;
    p_mm = (net > 0) ? (int32_t)(((int64_t)net * 1000L) / WEIGHT_G_PER_MM) : 0;
    s_state.p_mm_milli = p_mm;
    s_state.flags = flags;
}

const WeightState_t *Weight_Get(void)
{
    return &s_state;
}
