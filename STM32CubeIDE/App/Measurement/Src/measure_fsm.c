#include "measure_fsm.h"
#include "ad7799.h"
#include "adg888.h"
#include "bsp_gpio.h"
#include "platform_tick.h"
#include "main.h"
#include "usb_ft232.h"
#include "iwdg.h"
#include <string.h>

/* --- Временная диаграмма ТЗ 2.2.1 --- */
#define MEAS_SLOT_MS          480U
#define MEAS_SWITCH_MS        1920U
#define MEAS_ACTIVE_MS        3500U
#define MEAS_RDY_DEADLINE_MS  600U

/* REF_DET отключен - вызывает ложный NOREF при коммутации */
#define MEAS_USE_REF_DET      0U

#if (MEAS_USE_REF_DET != 0)
#define MEAS_REFDET           AD7799_CONF_REF_DET
#else
#define MEAS_REFDET           0U
#endif

typedef enum {
    SUB_WAIT_SLOT = 0,
    SUB_WAIT_RDY
} MeasSubState_t;

typedef struct {
    AD7799_Device_t dev;
    uint16_t        config;
    uint16_t        start_ms;
} MeasStepDesc_t;

/* Порядок и конфигурации строго по диаграмме */
static const MeasStepDesc_t s_steps[MEAS_STEP_COUNT] = {
    { AD7799_DEV_1, (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON),                0U },
    { AD7799_DEV_1, (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3 | MEAS_REFDET),  480U },
    { AD7799_DEV_1, (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2 | MEAS_REFDET),  960U },
    { AD7799_DEV_1, (uint16_t)(AD7799_CONF_BIPOLAR  | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1 | MEAS_REFDET), 1440U },
    { AD7799_DEV_2, (uint16_t)(AD7799_CONF_BIPOLAR  | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1 | MEAS_REFDET), 1920U },
    { AD7799_DEV_2, (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2 | MEAS_REFDET), 2400U },
    { AD7799_DEV_2, (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON),               2880U }
};

static MeasureResult_t s_work;
static MeasureResult_t s_published;

static uint8_t  s_active        = 0U;
static uint8_t  s_data_ready    = 0U;
static uint8_t  s_switched      = 0U;
static uint8_t  s_step          = 0U;
static MeasSubState_t s_sub     = SUB_WAIT_SLOT;
static uint32_t s_cycle_start   = 0U;
static uint32_t s_step_start    = 0U;
static uint32_t s_last_poll_ms  = 0U;
static uint32_t s_cycle_count   = 0U;
static uint32_t s_overrun_count = 0U;



/* ------------------------------------------------------------------------- */

static void Meas_StoreCode(uint8_t idx, int32_t code)
{
    switch (idx) {
        case MEAS_STEP_AVDD_D22: s_work.avdd_d22 = code; break;
        case MEAS_STEP_B8:       s_work.b8       = code; break;
        case MEAS_STEP_B6:       s_work.b6       = code; break;
        case MEAS_STEP_W_FWD:    s_work.w_fwd    = code; break;
        case MEAS_STEP_W_REV:    s_work.w_rev    = code; break;
        case MEAS_STEP_B7:       s_work.b7       = code; break;
        case MEAS_STEP_AVDD_D23: s_work.avdd_d23 = code; break;
        default: break;
    }
}

static void Meas_MarkTimeout(uint8_t idx)
{
    s_work.error_mask |= ((uint32_t)1U << idx);
    s_work.valid_mask &= (uint8_t)~((uint8_t)1U << idx);
    Meas_StoreCode(idx, 0);
}

/* Запись результата шага в s_work по индексам ТЗ (MeasureStep_t).
   Логика масок идентична неблокирующей версии. */
static void Meas_RecordStep(uint8_t idx, uint32_t code, uint8_t status, uint8_t ok)
{
	s_work.step_ms[idx]     = (uint16_t)(s_last_poll_ms - s_step_start);
    s_work.step_status[idx] = status;

    if ((status & AD7799_ST_NOREF) != 0U) {
        s_work.error_mask |= ((uint32_t)1U << (idx + 8U));
    }
    if ((status & AD7799_ST_ERR) != 0U) {
        s_work.error_mask |= ((uint32_t)1U << (idx + 16U));
    }

    if (ok != 0U) {
        s_work.valid_mask |= (uint8_t)((uint8_t)1U << idx);
        Meas_StoreCode(idx, (int32_t)code);
    } else {
        Meas_StoreCode(idx, 0);
    }

    /* Кормление после каждого шага: максимальный интервал внутри цикла
          ≈ 120 + 486 = 606 мс << 7 с (ТЗ 2.2.8). */
       LL_IWDG_ReloadCounter(IWDG);


}

static void Meas_Finish(void)
{
    uint8_t i;

    for (i = s_step; i < (uint8_t)MEAS_STEP_COUNT; i++) {
        Meas_MarkTimeout(i);
    }

    AD7799_SetPSW(AD7799_DEV_1, 0U);
    AD7799_SetPSW(AD7799_DEV_2, 0U);

    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);

    s_work.timestamp   = GetTick();
    s_work.cycle_start = s_cycle_start;

    s_published  = s_work;
    s_data_ready = 1U;
    s_active     = 0U;
    s_cycle_count++;
}

/* ------------------------------------------------------------------------- */

void MeasureFSM_Init(void)
{
    AD7799_Init();
    AD7799_SetPSW(AD7799_DEV_1, 0U);
    AD7799_SetPSW(AD7799_DEV_2, 0U);
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);

    memset(&s_work,      0, sizeof(s_work));
    memset(&s_published, 0, sizeof(s_published));

    s_active        = 0U;
    s_data_ready    = 0U;
    s_cycle_count   = 0U;
    s_overrun_count = 0U;
}

void MeasureFSM_Start(uint32_t cycle_start_tick)
{
    if (s_active != 0U) {
        s_overrun_count++;
        return;
    }

    memset(&s_work, 0, sizeof(s_work));

    s_cycle_start  = cycle_start_tick;
    s_step         = 0U;
    s_sub          = SUB_WAIT_SLOT;
    s_switched     = 0U;
    s_last_poll_ms = GetTick();

    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
    //лишние Platform_DelayUs(100000U);  /* 100 мс на стабилизацию ключей */

    /* PSW_1 включается автоматически при первом вызове AD7799_StartConversion */
    /* PSW_2 выключен до момента переключения на D23 */
    AD7799_SetPSW(AD7799_DEV_2, 0U);  /* Гарантированно выключен */

    s_active = 1U;
}


 void Test_MeasureAll(void)
{
    uint32_t fwd_d22_ain1, fwd_d22_ain2, fwd_d22_ain3, fwd_d22_avdd;
    uint32_t fwd_d23_ain1, fwd_d23_ain2, fwd_d23_ain3, fwd_d23_avdd;
    uint32_t rev_d22_ain1, rev_d22_ain2, rev_d22_ain3, rev_d22_avdd;
    uint32_t rev_d23_ain1, rev_d23_ain2, rev_d23_ain3, rev_d23_avdd;
    uint8_t status;

    USB_FT232_SendString("\r\n=== TEST START ===\r\n");

    /* ===== ЦИКЛ 1: REVERSE ===== */
    ADG888_SetPolarity(ADG888_POLARITY_REVERSE);
    Platform_DelayUs(10000U);   /* A: ADG888 tON ~60 нс; 10 мс — запас >10^5 */

    /* D22 */
    AD7799_SetPSW(AD7799_DEV_1, 1U);
    Platform_DelayUs(5000U);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &fwd_d22_ain1, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &fwd_d22_ain2, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &fwd_d22_ain3, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &fwd_d22_avdd, &status);

    AD7799_SetPSW(AD7799_DEV_1, 0U);
    Platform_DelayUs(10000U);

    /* D23 */
    AD7799_SetPSW(AD7799_DEV_2, 1U);
    Platform_DelayUs(5000U);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &fwd_d23_ain1, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &fwd_d23_ain2, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &fwd_d23_ain3, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &fwd_d23_avdd, &status);

    AD7799_SetPSW(AD7799_DEV_2, 0U);
    Platform_DelayUs(10000U);

    /* ===== ЦИКЛ 2: FORWARD ===== */
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
    Platform_DelayUs(10000U);   /* A: ADG888 tON ~60 нс; 10 мс — запас >10^5 */

    /* D22 */
    AD7799_SetPSW(AD7799_DEV_1, 1U);
    Platform_DelayUs(5000U);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &rev_d22_ain1, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &rev_d22_ain2, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &rev_d22_ain3, &status);

    AD7799_StartConversion(AD7799_DEV_1,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_1, &rev_d22_avdd, &status);

    AD7799_SetPSW(AD7799_DEV_1, 0U);
    Platform_DelayUs(10000U);

    /* D23 */
    AD7799_SetPSW(AD7799_DEV_2, 1U);
    Platform_DelayUs(5000U);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &rev_d23_ain1, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &rev_d23_ain2, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &rev_d23_ain3, &status);

    AD7799_StartConversion(AD7799_DEV_2,
        AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON, 1U);
    Platform_DelayUs(500000U);
    AD7799_ReadResult(AD7799_DEV_2, &rev_d23_avdd, &status);

    AD7799_SetPSW(AD7799_DEV_2, 0U);
    Platform_DelayUs(10000U);

    /* ===== ЕДИНЫЙ ВЫВОД ===== */
    USB_FT232_SendString("FORWARD\r\n");
    USB_FT232_Printf("D22: AIN1=%lu AIN2=%lu AIN3=%lu AVDD=%lu\r\n",
                     (unsigned long)fwd_d22_ain1, (unsigned long)fwd_d22_ain2,
                     (unsigned long)fwd_d22_ain3, (unsigned long)fwd_d22_avdd);
    USB_FT232_Printf("D23: AIN1=%lu AIN2=%lu AIN3=%lu AVDD=%lu\r\n",
                     (unsigned long)fwd_d23_ain1, (unsigned long)fwd_d23_ain2,
                     (unsigned long)fwd_d23_ain3, (unsigned long)fwd_d23_avdd);
    USB_FT232_SendString("REVERSE\r\n");
    USB_FT232_Printf("D22: AIN1=%lu AIN2=%lu AIN3=%lu AVDD=%lu\r\n",
                     (unsigned long)rev_d22_ain1, (unsigned long)rev_d22_ain2,
                     (unsigned long)rev_d22_ain3, (unsigned long)rev_d22_avdd);
    USB_FT232_Printf("D23: AIN1=%lu AIN2=%lu AIN3=%lu AVDD=%lu\r\n",
                     (unsigned long)rev_d23_ain1, (unsigned long)rev_d23_ain2,
                     (unsigned long)rev_d23_ain3, (unsigned long)rev_d23_avdd);
    USB_FT232_SendString("=== TEST END ===\r\n\r\n");
}


 /* Выдержка с обслуживанием протокола. Общая длительность НЕ сокращается
    (требование ТЗ 2.2.1 и прогрева моста ≥120 мс), а разбивается на паузы
    по 1 мс, в которых опрашивается приём команд. */
 static void Meas_WaitMs(uint32_t ms)
 {
     uint32_t i;
     for (i = 0U; i < ms; i++) {
         AD7799_PollHook();
         Platform_DelayUs(1000U);
     }
 }


/* ВНИМАНИЕ: блокирующая версия (проверена на плате). Порядок вызовов ключей,
   PSW и все задержки сохранены точно как в работающем варианте.
   Данные пишутся в s_work (MeasureResult_t) по индексам ТЗ.
   Все шаги  AD7799_FS_16_7HZ кроме 3 W_FWD (AIN1) и 4 W_REV (AIN1) - они на AD7799_FS_417HZ*/
void MeasureFSM_Task(void)
{
    uint32_t code;
    uint8_t  status;
    uint8_t  ok;

    /* Цикл выполняется только по запросу от MeasureFSM_Start() (TIM4, 6 с).
        Без этого измерения шли свободным ходом каждые ~3.9 с. */
     if (s_active == 0U) {
         return;
     }

     LL_IWDG_ReloadCounter(IWDG);   /* ТЗ 2.2.8: кормление в Task_Measure */

    memset(&s_work, 0, sizeof(s_work));

    /* ===== Фаза D22: по ТЗ прямая полярность (W_FWD, B6, B8) =====
       Плата v0.0: мост и SEN приходят на D22 при PB5=1, поэтому REVERSE. */
    ADG888_SetPolarity(ADG888_POLARITY_REVERSE);
    Platform_DelayUs(10000U); /* A: ADG888 tON ~60 нс; 10 мс — запас >10^5 */

    AD7799_SetPSW(AD7799_DEV_1, 1U);
    Platform_DelayUs(5000U);

    /* Шаг 0: D22 CH7 — монитор AVDD */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_1,
        (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON),
        1U, AD7799_FS_16_7HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_1, &code, &status);
    Meas_RecordStep(MEAS_STEP_AVDD_D22, code, status, ok);

    /* Шаг 1: D22 AIN3 — B8 (температура среды) */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_1,
        (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN3), 1U, AD7799_FS_16_7HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_1, &code, &status);
    Meas_RecordStep(MEAS_STEP_B8, code, status, ok);

    /* Шаг 2: D22 AIN2 — B6 (компенсация D22) */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_1,
        (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2), 1U, AD7799_FS_16_7HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_1, &code, &status);
    AD7799_HoldPSW(AD7799_DEV_1);
    Meas_RecordStep(MEAS_STEP_B6, code, status, ok);

    /* Требование: перед первым измерением веса мост должен быть запитан
           не менее 120 мс что бы переходные процессы на тензодатчике закончились.
            HoldPSW держит PSW замкнутым в Idle (конверсии нет),
           поэтому выдержка непрерывная. Для B6/B8/AVDD это не требуется. */
        Platform_DelayUs(120000U);

    /* Шаг 3: D22 AIN1 — W_FWD (вес, прямая полярность) */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_1,
        (uint16_t)(AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1),
        1U, AD7799_FS_417HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_1, &code, &status);
    Meas_RecordStep(MEAS_STEP_W_FWD, code, status, ok);

    Platform_DelayUs(1000U);    /* C: PSW_1 уже разомкнут после Single -> 1 мс достаточно */
       /* Эксклюзивность PSW: сначала гасим PSW_1, затем коммутируем ключи */
       AD7799_SetPSW(AD7799_DEV_1, 0U);

    /* ===== Фаза D23: по ТЗ обратная полярность (W_REV, B7) =====
       Плата v0.0: мост и SEN приходят на D23 при PB5=0, поэтому FORWARD. */
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
    Platform_DelayUs(10000U); /* A: ADG888 tON ~60 нс; 10 мс — запас >10^5 */

    AD7799_SetPSW(AD7799_DEV_2, 1U);
    Platform_DelayUs(5000U);

    /* Требование: ≥120 мс питания моста перед первым измерением веса.
       SetPSW уже записал Idle+PSW_ON; HoldPSW подтверждает удержание. */
    AD7799_HoldPSW(AD7799_DEV_2);
    Platform_DelayUs(120000U);

    /* Шаг 4: D23 AIN1 — W_REV (вес, обратная полярность) */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_2,
        (uint16_t)(AD7799_CONF_BIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(7) | AD7799_CONF_CH_AIN1), 1U, AD7799_FS_417HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_2, &code, &status);
    Meas_RecordStep(MEAS_STEP_W_REV, code, status, ok);

    /* Шаг 5: D23 AIN2 — B7 (компенсация D23) */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_2,
        (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_GAIN(0) | AD7799_CONF_CH_AIN2), 1U, AD7799_FS_16_7HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_2, &code, &status);
    Meas_RecordStep(MEAS_STEP_B7, code, status, ok);

    /* Шаг 6: D23 CH7 — монитор AVDD */
    s_step_start = GetTick();
    AD7799_StartConversionFS(AD7799_DEV_2,
        (uint16_t)(AD7799_CONF_UNIPOLAR | AD7799_CONF_BUF | AD7799_CONF_CH_AVDD_MON), 1U, AD7799_FS_16_7HZ);
    s_last_poll_ms = GetTick();          /* момент первого «готово» */
    ok = AD7799_ReadResult(AD7799_DEV_2, &code, &status);
    Meas_RecordStep(MEAS_STEP_AVDD_D23, code, status, ok);

    AD7799_SetPSW(AD7799_DEV_2, 0U);

    s_step = (uint8_t)MEAS_STEP_COUNT;   /* все шаги выполнены */
    Meas_Finish();                       /* PSW off, ключи в безопасное состояние, публикация */
}

/* Печать опубликованного результата. Подписи строго по ТЗ:
   D22 — прямая полярность (FWD), D23 — обратная (REV).
   Флаг s_data_ready НЕ сбрасывается здесь: его потребляет SuperCycle_Run()
   через MeasureFSM_IsDataReady(). Поэтому вызов печати — ДО SuperCycle_Run().
	Вызывается из SuperCycle_Run() в ветке IsDataReady: флаг уже потреблён,
   поэтому проверка s_data_ready здесь не нужна. */
void MeasureFSM_PrintResult(void)
{
    const MeasureResult_t *r = &s_published;

    USB_FT232_SendString("FORWARD (D22)\r\n");
    USB_FT232_Printf("D22: AVDD=%ld AIN3(B8)=%ld AIN2(B6)=%ld AIN1(W_FWD)=%ld\r\n",
                     (long)r->avdd_d22, (long)r->b8, (long)r->b6, (long)r->w_fwd);
    USB_FT232_SendString("REVERSE (D23)\r\n");
    USB_FT232_Printf("D23: AIN1(W_REV)=%ld AIN2(B7)=%ld AVDD=%ld\r\n",
                     (long)r->w_rev, (long)r->b7, (long)r->avdd_d23);
    USB_FT232_SendString("=== MEASURE COMPLETE ===\r\n\r\n");
}

void MeasureFSM_Reset(void)
{
    AD7799_SetPSW(AD7799_DEV_1, 0U);
    AD7799_SetPSW(AD7799_DEV_2, 0U);
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
    s_active     = 0U;
    s_data_ready = 0U;
    s_step       = 0U;
    s_sub        = SUB_WAIT_SLOT;
}

uint8_t MeasureFSM_IsActive(void) { return s_active; }

uint8_t MeasureFSM_IsDataReady(void)
{
    if (s_data_ready != 0U) {
        s_data_ready = 0U;
        return 1U;
    }
    return 0U;
}

MeasureResult_t        MeasureFSM_GetResult(void)    { return s_published; }
const MeasureResult_t *MeasureFSM_GetResultPtr(void) { return &s_published; }
uint32_t               MeasureFSM_GetCycleCount(void){ return s_cycle_count; }
uint32_t               MeasureFSM_GetOverrunCount(void) { return s_overrun_count; }
