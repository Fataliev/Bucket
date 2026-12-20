#include "status.h"
#include "lsm303.h"
#include "main.h"
#include "measure_fsm.h"
#include "weight_math.h"
#include "accu_logic.h"
#include "proto_ascii.h"
#include "usb_ft232.h"
#include "platform_tick.h"
#include "config_store.h"
#include "super_cycle.h"
#include "rtd_temp.h"
#include <stddef.h>

#define STATUS_BUCKET_LEVEL_80_MILLI  160000L   /* 160.00 мм из 200 мм */
#define STATUS_TEMP_DEFAULT_MILLI     25000L    /* +25.0 °C: формул пересчёта RTD B6/B7/B8 нет */
#define STATUS_USB_BLOCK_MS           300000U   /* 5 минут (ТЗ 2.4.3) */

static uint8_t  s_reset_power = 0U;
static uint8_t  s_reset_sw = 0U;
static uint32_t s_supply_mv = 0U;
static uint8_t  s_heater_on = 0U;

static uint8_t  s_usb_prev = 0U;
static uint8_t  s_ext_blocked = 0U;
static uint32_t s_ext_block_t0 = 0U;
static uint16_t s_weight_latched = 0U;

/* Код AVDD-монитора -> милливольты: code/2^24 * 1.17 В * 6 = code * 7020 / 2^24. */
static uint32_t Status_AvddToMv(int32_t code)
{
    if (code <= 0) { return 0U; }
    return (uint32_t)(((uint64_t)code * 7020U) >> 24);
}

void Status_Init(void)
{
    s_reset_power = 0U;
    s_reset_sw = 0U;
    s_supply_mv = 0U;
    s_heater_on = 0U;
    s_usb_prev = 0U;
    s_ext_blocked = 0U;
    s_ext_block_t0 = 0U;
    s_weight_latched = 0U;
}

/* Причина сброса фиксируется в main.c из RCC->CSR ДО RCC_CSR_RMVF. */
void Status_SetResetCause(uint32_t rcc_csr)
{
    s_reset_power = ((rcc_csr & RCC_CSR_PORRSTF) != 0U) ? 1U : 0U;
    s_reset_sw = ((rcc_csr & (RCC_CSR_SFTRSTF | RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF)) != 0U) ? 1U : 0U;
}

/* Биты +4/+8 сбрасываются после выдачи статуса в ответе (M/E или aD2!). */
void Status_ClearResetCause(void)
{
    s_reset_power = 0U;
    s_reset_sw = 0U;
    s_weight_latched = 0U;
}

/* ТЗ 2.4.3: переход DTR# (PA11) в LOW = USB подключён; на 5 минут
   блокируем SDI-12/RS-485. Возвращает 1, пока блокировка активна. */
uint8_t Status_ExtBlocked(void)
{
    uint8_t  usb = (USB_FT232_GetState() == USB_CONNECTED) ? 1U : 0U;
    uint32_t now = GetTick();

    if ((usb != 0U) && (s_usb_prev == 0U)) {
        s_ext_blocked  = 1U;
        s_ext_block_t0 = now;
    }
    s_usb_prev = usb;

    if ((s_ext_blocked != 0U) && ((uint32_t)(now - s_ext_block_t0) >= STATUS_USB_BLOCK_MS)) {
        s_ext_blocked = 0U;
    }
    return s_ext_blocked;
}

/* Фоновая задача 1 Гц: опрос DTR/USB (для блокировки) и статусов. */
void Status_Task(void)
{
    (void)Status_ExtBlocked();
    Accel_Task();
}

uint16_t Status_GetHeater(void)
{
    /* Модуль обогрева (PID/ШИМ/DS18B20) в прошивке не реализован:
       обогрев считается выключенным/отсутствующим (+128, таблица 16). */
    (void)s_heater_on;
    return (uint16_t)STATUS_HEAT_OFF;
}

uint16_t Status_GetDevice(void)
{
    const WeightState_t *w = Weight_Get();
    uint16_t st = 0U;

    if (w->p_mm_milli >= STATUS_BUCKET_LEVEL_80_MILLI) {
        st |= (uint16_t)STATUS_DEV_BUCKET_FULL;
    }
    if (USB_FT232_GetState() == USB_CONNECTED) {
        st |= (uint16_t)STATUS_DEV_USB;
    }
    if (s_reset_power != 0U) {
        st |= (uint16_t)STATUS_DEV_POWER_RST;
    }
    if (s_reset_sw != 0U) {
        st |= (uint16_t)STATUS_DEV_SW_RST;
    }
    /* Биты веса совпадают по значению с маской Device Status. Защёлкнуты
       до выдачи в ответе (ТЗ 2.10.1), повтор сохраняющейся причины — снова. */
    st |= (uint16_t)(s_weight_latched & (uint16_t)(WEIGHT_DEV_JUMP | WEIGHT_DEV_UNSTABLE |
                                                   WEIGHT_DEV_INVALID | WEIGHT_DEV_BELOW_MIN |
                                                   WEIGHT_DEV_ABOVE_MAX));
    st |= (uint16_t)(w->flags & (uint16_t)(WEIGHT_DEV_JUMP | WEIGHT_DEV_UNSTABLE |
                                           WEIGHT_DEV_INVALID | WEIGHT_DEV_BELOW_MIN |
                                           WEIGHT_DEV_ABOVE_MAX));
    /* +32 (<7 В) не формируется: AVDD-монитор D23 (~4.93 В = 5VA) не является
       напряжением питания 12 В; измерения питающего напряжения в коде нет. */
    if ((w->calibrated == 0U) || (Temperature_GetSource() == TEMP_SRC_NO)) {
        st |= (uint16_t)STATUS_DEV_NO_CALIB;
    }
    return st;
}

/* Перекрытие weak-хука Proto_Ascii_GetData: базовые единицы —
   интенсивность мм/мин, накопления и ведро в мм, температуры в °C (тысячные).
   Пересчёт в выбранные единицы делают форматтеры ASCII/SDI-12. */
void Proto_Ascii_GetData(Proto_Ascii_Data_t *d)
{
    const WeightState_t *w = Weight_Get();

    if (d == NULL) { return; }

    d->intensity_m  = Accu_GetIntensityMilli();
    d->accu_rt_m    = Accu_GetRtMilli();
    d->accu_nrt_m   = Accu_GetNrtMilli();
    d->accu_total_m = Accu_GetTotalMilli();
    d->bucket_rt_m  = w->p_mm_milli;
    d->bucket_nrt_m = w->p_mm_milli;
    d->intensity_dec = 2U;
    d->accu_dec      = 2U;
    d->bucket_dec    = 2U;

    /* T_LC (DS18B20 -> B8 -> B6); остальные температуры пока заглушка +25.0. */
    d->temp_load_m        = Temperature_GetTlcMilli();
    d->temp_electronics_m = STATUS_TEMP_DEFAULT_MILLI;
    d->temp_orifice_m     = STATUS_TEMP_DEFAULT_MILLI;

    d->supply_voltage_m = (int32_t)s_supply_mv;
    d->heater_status    = (int32_t)Status_GetHeater();
    d->device_status    = (int32_t)Status_GetDevice();
}

/* Перекрытие weak-хука Proto_Ascii_AccuReset:
   0 -> Accu RT/NRT и Accu NRT; 1 -> Accu total NRT (таблица 15 ТЗ). */
void Proto_Ascii_AccuReset(uint8_t total_only)
{
    Accu_Reset(total_only);
}

/* Перекрытие weak-хука Proto_Ascii_HeaterSet. */
void Proto_Ascii_HeaterSet(uint8_t on)
{
    s_heater_on = (on != 0U) ? 1U : 0U;
}

/* Перекрытие weak-хука из super_cycle.c: обработка готового цикла. */
void Measurement_OnResult(void)
{
    const MeasureResult_t *r = MeasureFSM_GetResultPtr();

    if (r == NULL) { return; }

    RtdTemp_Update(r);
    Weight_Update(r);
    s_weight_latched |= (uint16_t)(Weight_Get()->flags & (uint16_t)(WEIGHT_DEV_JUMP | WEIGHT_DEV_UNSTABLE |
                                                                    WEIGHT_DEV_INVALID | WEIGHT_DEV_BELOW_MIN |
                                                                    WEIGHT_DEV_ABOVE_MAX));
    Accu_Update(Weight_Get());

    if ((r->valid_mask & (uint8_t)(1U << MEAS_STEP_AVDD_D23)) != 0U) {
        s_supply_mv = Status_AvddToMv(r->avdd_d23);
    }
}
