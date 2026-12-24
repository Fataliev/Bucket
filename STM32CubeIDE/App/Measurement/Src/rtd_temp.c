#include "rtd_temp.h"
#include "config_store.h"
#include "onewire_uart.h"
#include "platform_tick.h"
#include <stddef.h>

/* Pt1000, IEC 60751: R(T) в миллиомах для T = -40..+60 C, шаг 1 C. */
static const int32_t s_pt1000_mohm[] = {
    842707, 846663, 850619, 854573, 858526, 862478, 866428, 870377,
    874325, 878271, 882217, 886160, 890103, 894044, 897985, 901923,
    905861, 909797, 913732, 917666, 921599, 925530, 929461, 933390,
    937317, 941244, 945169, 949093, 953016, 956938, 960859, 964778,
    968696, 972613, 976529, 980444, 984358, 988270, 992181, 996091,
    1000000, 1003908, 1007814, 1011720, 1015624, 1019527, 1023429, 1027330,
    1031229, 1035128, 1039025, 1042921, 1046816, 1050710, 1054603, 1058495,
    1062385, 1066274, 1070162, 1074049, 1077935, 1081820, 1085703, 1089585,
    1093467, 1097347, 1101225, 1105103, 1108980, 1112855, 1116729, 1120602,
    1124474, 1128345, 1132215, 1136083, 1139950, 1143817, 1147681, 1151545,
    1155408, 1159270, 1163130, 1166989, 1170847, 1174704, 1178560, 1182414,
    1186268, 1190120, 1193971, 1197821, 1201670, 1205518, 1209364, 1213210,
    1217054, 1220897, 1224739, 1228579, 1232419
};

#define RTD_TABLE_LEN       (sizeof(s_pt1000_mohm) / sizeof(s_pt1000_mohm[0]))
#define RTD_ADC_FULL        16777216LL
#define RTD_R_SERIES_MOHM   24000000LL      /* 24 кОм * 1000 */
#define RTD_ALPHA_DEFAULT   1000L           /* 1.000 */

/* B8 (после пересчёта номиналов: R93=2k, R92=33.2k, R90=R91=33.2k):
   Va = V5*2000/(2000+2000) = V5/2, усиление дифкаскада 1+2k = 3 (k=R90/R92=1). */
#define B8_VA_SCALE_1E6     500000LL        /* 2000/(2000+2000) * 1e6 */
#define B8_DIFF_GAIN        3000LL          /* (1+2*1) * 1000 */
#define B8_R95_OHM          2000LL
#define B8_SCALE            1000000LL

static RtdTempState_t s_state;
static int32_t s_alpha_b6 = RTD_ALPHA_DEFAULT;
static int32_t s_alpha_b7 = RTD_ALPHA_DEFAULT;
static int32_t s_ds_milli = 0;
static uint8_t s_ds_valid = 0U;
static uint8_t s_inited = 0U;
static uint8_t s_ds_rom[8] = {0}; // Хранит ROM-адрес DS18B20
static uint32_t s_last_ds_update = 0U; // Время последнего обновления DS18B20

/* Функция для ограничения температуры */
static int32_t Rtd_ClampTemp(int32_t t)
{
    if (t < -40000L) { return -40000L; }
    if (t > 60000L)  { return 60000L; }
    return t;
}

/* R (мОм) -> температура (тысячные C) по таблице с линейной интерполяцией.
   Возвращает 1, если R в диапазоне таблицы. */
static uint8_t Rtd_RToTemp(uint64_t r_mohm, int32_t *t_milli)
{
    uint32_t lo = 0U;
    uint32_t hi = (uint32_t)(RTD_TABLE_LEN - 1U);

    if ((r_mohm < (uint64_t)s_pt1000_mohm[0]) ||
        (r_mohm > (uint64_t)s_pt1000_mohm[hi])) {
        *t_milli = 0;
        return 0U;
    }

    /* Бинарный поиск интервала [lo, lo+1]. */
    while ((hi - lo) > 1U) {
        uint32_t mid = (lo + hi) / 2U;
        if (r_mohm >= (uint64_t)s_pt1000_mohm[mid]) { lo = mid; }
        else                                        { hi = mid; }
    }

    if (r_mohm == (uint64_t)s_pt1000_mohm[lo]) {
        *t_milli = (int32_t)(-40000L + (int32_t)lo * 1000L);
        return 1U;
    }

    {
        uint64_t r0 = (uint64_t)s_pt1000_mohm[lo];
        uint64_t dr = (uint64_t)s_pt1000_mohm[lo + 1U] - r0;
        uint64_t frac;

        if (dr == 0ULL) {
            *t_milli = 0;
            return 0U;
        }
        frac = ((r_mohm - r0) * 1000ULL + (dr / 2ULL)) / dr;
        if (frac > 1000ULL) { frac = 1000ULL; }
        *t_milli = Rtd_ClampTemp(-40000L + (int32_t)lo * 1000L + (int32_t)frac);
    }
    return 1U;
}

/* B6/B7: x = code/2^24 = R/(24000+R) (номинально, alpha=1). */
static uint8_t Rtd_CodeToTemp(uint32_t code, int32_t alpha_milli, int32_t *t_milli)
{
    int64_t den;
    int64_t num;
    uint64_t r_mohm;

    // Для проверки кода валиден
    if ((code == 0U) || (code >= 0x00FFFFFFU)) {
        *t_milli = 0;
        return 0U;
    }
    
    den = (int64_t)alpha_milli * RTD_ADC_FULL - 1000LL * (int64_t)code;
    if (den <= 0LL) {
        *t_milli = 0;
        return 0U;
    }
    
    num = RTD_R_SERIES_MOHM * 1000LL * (int64_t)code;   /* 24e9 * code */
    r_mohm = (uint64_t)num / (uint64_t)den;
    
    // Добавим проверку на корректность вычисленной R
    if (r_mohm == 0ULL) {
        *t_milli = 0;
        return 0U;
    }
    
    if (Rtd_RToTemp(r_mohm, t_milli) == 0U) { 
        return 0U; 
    }
    
    return 1U;
}

/* B8: Vb/V5 = Va/V5 + (Udiff/Vref)/(1+2*R90/R92); Vref=V5 номинально. */
static uint8_t Rtd_B8CodeToTemp(uint32_t code, int32_t *t_milli)
{
    uint64_t x_scaled;
    uint64_t y_scaled;
    uint64_t r_mohm;

    if ((code == 0U) || (code >= 0x00FFFFFFU)) {
        *t_milli = 0;
        return 0U;
    }
    x_scaled = ((uint64_t)code * (uint64_t)B8_SCALE) / (uint64_t)RTD_ADC_FULL;
    if (x_scaled == 0ULL) {
        *t_milli = 0;
        return 0U;
    }
    y_scaled = B8_VA_SCALE_1E6 + (x_scaled * 1000ULL) / (uint64_t)B8_DIFF_GAIN;
    if ((y_scaled == 0ULL) || (y_scaled >= (uint64_t)B8_SCALE)) {
        *t_milli = 0;
        return 0U;
    }
    r_mohm = ((uint64_t)B8_R95_OHM * 1000ULL * ((uint64_t)B8_SCALE - y_scaled)) / y_scaled;
    if (Rtd_RToTemp(r_mohm, t_milli) == 0U) {
        *t_milli = 0;
        return 0U;
    }
    return 1U;
}

void RtdTemp_Init(void)
{
    const ConfigCalib_t *cal = Config_GetCalib();

    s_alpha_b6 = RTD_ALPHA_DEFAULT;
    s_alpha_b7 = RTD_ALPHA_DEFAULT;
    if ((cal != NULL) && (cal->valid != 0U)) {
        if ((cal->b6_alpha_milli >= 900U) && (cal->b6_alpha_milli <= 1100U)) {
            s_alpha_b6 = (int32_t)cal->b6_alpha_milli;
        }
        if ((cal->b7_alpha_milli >= 900U) && (cal->b7_alpha_milli <= 1100U)) {
            s_alpha_b7 = (int32_t)cal->b7_alpha_milli;
        }
    }

    s_state.b6_milli = 0;
    s_state.b7_milli = 0;
    s_state.b8_milli = 0;
    s_state.b6_valid = 0U;
    s_state.b7_valid = 0U;
    s_state.b8_valid = 0U;
    s_state.tlc_milli = TEMP_TLC_DEFAULT_MILLI;
    s_state.tsrc = TEMP_SRC_NO;
    s_ds_milli = 0;
    s_ds_valid = 0U;
    s_inited = 1U;
}

void Temperature_SetDs18b20(int32_t t_milli, uint8_t valid)
{
    if (valid != 0U) {
        s_ds_milli = t_milli;
        s_ds_valid = 1U;
    } else {
        s_ds_valid = 0U;
        s_ds_milli = 0;
    }
}

void RtdTemp_Update(const MeasureResult_t *r)
{
    int32_t  t = 0;
    uint8_t  ok;

    if (s_inited == 0U) { RtdTemp_Init(); }
    if (r == NULL) { return; }

    s_state.b6_valid = 0U;
    s_state.b6_milli = 0;
    if ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_B6)) != 0U) {
        ok = Rtd_CodeToTemp((uint32_t)r->b6 & 0xFFFFFFU, s_alpha_b6, &t);
        if (ok != 0U) {
            s_state.b6_valid = 1U;
            s_state.b6_milli = t;
        }
    }

    s_state.b7_valid = 0U;
    s_state.b7_milli = 0;
    if ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_B7)) != 0U) {
        ok = Rtd_CodeToTemp((uint32_t)r->b7 & 0xFFFFFFU, s_alpha_b7, &t);
        if (ok != 0U) {
            s_state.b7_valid = 1U;
            s_state.b7_milli = t;
        }
    }

    s_state.b8_valid = 0U;
    s_state.b8_milli = 0;
    if ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_B8)) != 0U) {
        ok = Rtd_B8CodeToTemp((uint32_t)r->b8 & 0xFFFFFFU, &t);
        if (ok != 0U) {
            s_state.b8_valid = 1U;
            s_state.b8_milli = t;
        }
    }

    if (s_ds_valid != 0U) {
        s_state.tlc_milli = s_ds_milli;
        s_state.tsrc = TEMP_SRC_DS18B20;
    } else if (s_state.b8_valid != 0U) {
        s_state.tlc_milli = s_state.b8_milli;
        s_state.tsrc = TEMP_SRC_B8;
    } else if (s_state.b6_valid != 0U) {
        s_state.tlc_milli = s_state.b6_milli;
        s_state.tsrc = TEMP_SRC_B6;
    } else {
        s_state.tlc_milli = TEMP_TLC_DEFAULT_MILLI;
        s_state.tsrc = TEMP_SRC_NO;
    }
}

const RtdTempState_t *RtdTemp_Get(void)
{
    return &s_state;
}

int32_t Temperature_GetTlcMilli(void)
{
    if (s_inited == 0U) { RtdTemp_Init(); }
    return s_state.tlc_milli;
}

uint8_t Temperature_GetSource(void)
{
    if (s_inited == 0U) { RtdTemp_Init(); }
    return s_state.tsrc;
}

const char *Temperature_GetSourceName(void)
{
    switch (Temperature_GetSource()) {
        case TEMP_SRC_DS18B20: return "DS18B20";
        case TEMP_SRC_B8:      return "B8";
        case TEMP_SRC_B6:      return "B6";
        default:               return "NO";
    }
}

/**
 * @brief Опрос DS18B20 с периодичностью не чаще 1 раза в 10 секунд
 * @return 1, если успешно прочитано; 0 - если ошибка или не время для опроса
 */
uint8_t RtdTemp_UpdateDs18b20(void)
{
    uint32_t now = GetTick();
    
    // Не чаще 1 раза в 10 секунд
    if ((now - s_last_ds_update) < 10000U) {
        return 0;
    }
    
    s_last_ds_update = now;
    
    // Пытаемся опросить DS18B20
    int32_t temperature;
    if (OW_ReadTemperature(s_ds_rom, &temperature)) {
        Temperature_SetDs18b20(temperature, 1);
        return 1;
    }
    
    // Если опрос не удался - устанавливаем DS18B20 как невалидный
    Temperature_SetDs18b20(0, 0);
    return 0;
}
