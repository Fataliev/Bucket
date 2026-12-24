#include "super_cycle.h"
#include "main.h"
#include "platform_events.h"
#include "platform_tick.h"
#include "bsp_gpio.h"
#include "adg888.h"
#include "ad7799.h"
#include "usb_ft232.h"
#include "measure_fsm.h"
#include "proto_parser.h"
#include "iwdg.h"
#include "weight_math.h"
#include "accu_logic.h"
#include "status.h"
#include "rtd_temp.h"
#include "config_store.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SC_ENABLE_MEASURE    1
#define SC_TIMING_DEMO       0  /* каркас диаграммы больше не нужен */

#define SC_DEBUG_HEARTBEAT   0	/* заменяется печатью результата */
#define SC_DEBUG_MEASURE     1
#define SC_DEBUG_DIAG        1   /* ВРЕМЕННО: строка [D] раз в 1 с */
#define SC_DIAG_SPI          1   /* ВРЕМЕННО: печатать состояние AD7799 в середине цикла */
#define SC_RAW_CACHE_SIZE    1024U /* [M0]+[M1]+[C]+[K]+[H] */
#define SC_FMT_SIZE          384U  /* буфер одной форматированной строки */

#define SC_BLOCK_M0          0U
#define SC_BLOCK_M1          1U
#define SC_BLOCK_C           2U
#define SC_BLOCK_K           3U
#define SC_BLOCK_H           4U
#define SC_BLOCK_COUNT       5U

static uint32_t AvddToMv(int32_t code);
static void     Debug_PrintM0(const MeasureResult_t *r);
static void     Debug_PrintM1(const MeasureResult_t *r);


/* Заглушки модулей Этапов 4..7. Слабые символы перекрываются реальными
   реализациями без единой правки планировщика. */

/* Заглушка Heater: кормит IWDG раз в 1 с (ТЗ 2.2.8).
   Реальная реализация обязана делать то же самое. */
__attribute__((weak)) void Heater_Task(void) { LL_IWDG_ReloadCounter(IWDG); }

__attribute__((weak)) void Status_Task(void) { }
__attribute__((weak)) void Comms_Task(void)  { }
__attribute__((weak)) void Usb_Task(void)    { }
__attribute__((weak)) void Log_Task(void)    { }
__attribute__((weak)) void Measurement_OnResult(void) { }

static uint32_t s_cycle_count = 0U;
static uint32_t s_max_cycles  = 0U;
static uint8_t  s_meas_active = 0U;

static void Task_Led(void);
static void Profile_Init(void);

/* --- Реестр фоновых задач (ТЗ п.7.1.a) --- */
typedef struct {
    void          (*fn)(void);
    PlatformEvent_t event;
} TaskItem_t;

static const TaskItem_t s_registry[] = {
    { Comms_Task,  PLATFORM_EV_UART3_IDLE },
    { Usb_Task,    PLATFORM_EV_USB_RX     },
    { Heater_Task, PLATFORM_EV_1HZ        },
    { Status_Task, PLATFORM_EV_1HZ        },
    { Log_Task,    PLATFORM_EV_1HZ        },
    { Task_Led,    PLATFORM_EV_100MS      }
};
#define SC_TASK_COUNT  (sizeof(s_registry) / sizeof(s_registry[0]))

static void Profile_Init(void)
{
    /* DWT CYCCNT — счётчик тактов ядра для замера отзывчивости планировщика */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
}

void SuperCycle_Init(void)
{
    Profile_Init();
    s_cycle_count = 0U;
    s_max_cycles  = 0U;
    s_meas_active = 0U;
}




/* --- Кэш готового ответа: собирается по факту готовности данных,
       а не по запросу. На команду остаётся только выдать буфер. --- */
static char     s_raw_cache[SC_RAW_CACHE_SIZE];
static uint16_t s_raw_len = 0U;
static uint8_t  s_capture = 0U;      /* 1 = копить в кэш, 0 = печатать в USB */
static uint32_t s_cache_builds = 0U; /* сколько раз кэш пересобирался */
static char     s_fmt[SC_FMT_SIZE];  /* только контекст главного цикла */
static uint16_t s_block_off[SC_BLOCK_COUNT];
static uint16_t s_block_len[SC_BLOCK_COUNT];
static uint8_t  s_block_present[SC_BLOCK_COUNT];

static void Dbg_Printf(const char *fmt, ...)
{
    va_list ap;
    int     n;

    va_start(ap, fmt);
    n = vsnprintf(s_fmt, sizeof(s_fmt), fmt, ap);
    va_end(ap);
    if (n <= 0) { return; }
    if ((uint32_t)n >= sizeof(s_fmt)) { n = (int)sizeof(s_fmt) - 1; }

    if (s_capture != 0U) {
        if (((uint32_t)s_raw_len + (uint32_t)n) < SC_RAW_CACHE_SIZE) {
            memcpy(&s_raw_cache[s_raw_len], s_fmt, (size_t)n);
            s_raw_len = (uint16_t)(s_raw_len + (uint16_t)n);
            s_raw_cache[s_raw_len] = '\0';
        }
    } else {
        USB_FT232_SendString(s_fmt);
    }
}


/* Код AVDD-монитора -> милливольты: code/2^24 * 1.17 В * 6 = code * 7020 / 2^24 */
static uint32_t AvddToMv(int32_t code)
{
    if (code <= 0) { return 0U; }
    return (uint32_t)(((uint64_t)code * 7020U) >> 24);
}

/* Милли-единицы -> строка вида "37.280" / "-12.345" / "0.000". */
static void FormatMilli3(char *out, size_t out_size, int32_t milli)
{
    int32_t a = (milli < 0) ? -milli : milli;
    snprintf(out, out_size, "%s%ld.%03ld",
             (milli < 0) ? "-" : "", (long)(a / 1000), (long)(a % 1000));
}

static void Debug_PrintM0(const MeasureResult_t *r)
{
    Dbg_Printf("[M0],c=%lu,dur_ms=%lu,fwd=0x%06lX,rev=0x%06lX,b6=0x%06lX,b8=0x%06lX,b7=0x%06lX,avdd22_mv=%lu,avdd23_mv=%lu,\r\n",
        (unsigned long)MeasureFSM_GetCycleCount(),
        (unsigned long)(r->timestamp - r->cycle_start),
        (unsigned long)r->w_fwd, (unsigned long)r->w_rev,
        (unsigned long)r->b6, (unsigned long)r->b8, (unsigned long)r->b7,
        (unsigned long)AvddToMv(r->avdd_d22), (unsigned long)AvddToMv(r->avdd_d23));
}

static void Debug_PrintM1(const MeasureResult_t *r)
{
    Dbg_Printf("[M1],rdy0=%u,rdy1=%u,rdy2=%u,rdy3=%u,rdy4=%u,rdy5=%u,rdy6=%u,st0=0x%02X,st1=0x%02X,st2=0x%02X,st3=0x%02X,st4=0x%02X,st5=0x%02X,st6=0x%02X,mode0=0x%04X,valid=0x%02X,err=0x%08lX,ovr=%lu,\r\n",
        r->step_ms[0], r->step_ms[1], r->step_ms[2], r->step_ms[3],
        r->step_ms[4], r->step_ms[5], r->step_ms[6],
        r->step_status[0], r->step_status[1], r->step_status[2], r->step_status[3],
        r->step_status[4], r->step_status[5], r->step_status[6],
        r->step_mode[0], r->valid_mask,
        (unsigned long)r->error_mask, (unsigned long)MeasureFSM_GetOverrunCount());
}


void SuperCycle_Run(void)
{
    uint32_t t_start = DWT->CYCCNT;
    uint32_t elapsed;
    uint8_t  pending[PLATFORM_EV_COUNT];
    uint32_t i;

    /* 1. Старт цикла от мастер-таймера TIM4 */
    if (Events_Consume(PLATFORM_EV_CYCLE_6S) != 0U) {
        s_cycle_count++;
        MeasureFSM_Start(Events_GetCycleStartTick());
    }

    /* 2. Приём и разбор команд — ДО измерения: MeasureFSM_Task()
          блокирует ~1.85 с, ответ не должен ждать его завершения.
          USB_FT232_Receive() — неблокирующее чтение кольцевого буфера,
          заполняемого в USB_FT232_IRQHandler(). */
    {
        uint8_t  rx_buf[32];
        uint16_t rx_n = USB_FT232_Receive(rx_buf, (uint16_t)sizeof(rx_buf));
        if (rx_n > 0U) {
            Proto_RxPush(PROTO_PORT_USB, rx_buf, rx_n);
        }
    }
    Proto_Task();

    /* 2b. Измерительный FSM — прямой вызов вне реестра (ТЗ п.7.2) */
    MeasureFSM_Task();

    s_meas_active = MeasureFSM_IsActive();

    if (MeasureFSM_IsDataReady() != 0U) {
        /* Сначала пересчёт веса/накоплений/статусов, затем сборка ответа:
           [C] должен содержать значения текущего цикла. */
        Measurement_OnResult();   /* weight_math -> accu_logic -> status */
        SuperCycle_BuildRawCache();
    }

    /* 3. Снимок флагов: одно событие обслуживает несколько задач */
    for (i = 0U; i < (uint32_t)PLATFORM_EV_COUNT; i++) {
        /* CYCLE_6S обслуживается только в шаге 1: иначе метка старта
           теряется, если TIM4 сработал во время блокирующего измерения. */
        if ((PlatformEvent_t)i == PLATFORM_EV_CYCLE_6S) {
            pending[i] = 0U;
            continue;
        }
        pending[i] = Events_Consume((PlatformEvent_t)i);
    }

    /* 4. Фоновые задачи по расписанию */
    for (i = 0U; i < SC_TASK_COUNT; i++) {
        if (pending[s_registry[i].event] != 0U) {
            s_registry[i].fn();
        }
    }

    /* 5. Профиль отзывчивости */
    elapsed = DWT->CYCCNT - t_start;
    if (elapsed > s_max_cycles) {
        s_max_cycles = elapsed;
    }


}

/* Печать сырых кодов по запросу (старый SuperCycle_PrintRaw). */
void SuperCycle_PrintRaw(void)
{
    const MeasureResult_t *r = MeasureFSM_GetResultPtr();

    Debug_PrintM0(r);
    Debug_PrintM1(r);
}

static void Cache_BeginBlock(uint8_t block)
{
    if ((s_capture != 0U) && (block < SC_BLOCK_COUNT)) {
        s_block_off[block] = s_raw_len;
        s_block_present[block] = 1U;
    }
}

static void Cache_EndBlock(uint8_t block)
{
    if ((s_capture != 0U) && (block < SC_BLOCK_COUNT) && (s_block_present[block] != 0U)) {
        s_block_len[block] = (uint16_t)(s_raw_len - s_block_off[block]);
    }
}

/* Пересборка готового ответа. Вызывается один раз по готовности данных. */
void SuperCycle_BuildRawCache(void)
{
    uint8_t i;

    s_raw_len      = 0U;
    s_raw_cache[0] = '\0';
    for (i = 0U; i < SC_BLOCK_COUNT; i++) {
        s_block_off[i] = 0U;
        s_block_len[i] = 0U;
        s_block_present[i] = 0U;
    }
    s_capture = 1U;

    Cache_BeginBlock(SC_BLOCK_M0);
    Debug_PrintM0(MeasureFSM_GetResultPtr());
    Cache_EndBlock(SC_BLOCK_M0);

    Cache_BeginBlock(SC_BLOCK_M1);
    Debug_PrintM1(MeasureFSM_GetResultPtr());
    Cache_EndBlock(SC_BLOCK_M1);

    Cache_BeginBlock(SC_BLOCK_C);
    {
        const WeightState_t  *w   = Weight_Get();
        const RtdTempState_t *t   = RtdTemp_Get();
        const ConfigCalib_t  *cal = Config_GetCalib();
        int32_t tare_g = ((cal != NULL) && (cal->valid != 0U)) ? cal->tare_g : 0;
        char tlc_s[16];
        char tb6_s[16];
        char tb7_s[16];
        char tb8_s[16];
        char pmm_s[16];
        char int_s[16];
        char rt_s[16];
        char nrt_s[16];
        char tot_s[16];

        FormatMilli3(tlc_s, sizeof(tlc_s), (int32_t)t->tlc_milli);
        if (t->b6_valid != 0U) { FormatMilli3(tb6_s, sizeof(tb6_s), (int32_t)t->b6_milli); }
        else                   { snprintf(tb6_s, sizeof(tb6_s), "ERR"); }
        if (t->b7_valid != 0U) { FormatMilli3(tb7_s, sizeof(tb7_s), (int32_t)t->b7_milli); }
        else                   { snprintf(tb7_s, sizeof(tb7_s), "ERR"); }
        if (t->b8_valid != 0U) { FormatMilli3(tb8_s, sizeof(tb8_s), (int32_t)t->b8_milli); }
        else                   { snprintf(tb8_s, sizeof(tb8_s), "ERR"); }
        FormatMilli3(pmm_s, sizeof(pmm_s), (int32_t)w->p_mm_milli);
        FormatMilli3(int_s, sizeof(int_s), (int32_t)Accu_GetIntensityMilli());
        FormatMilli3(rt_s, sizeof(rt_s), (int32_t)Accu_GetRtMilli());
        FormatMilli3(nrt_s, sizeof(nrt_s), (int32_t)Accu_GetNrtMilli());
        FormatMilli3(tot_s, sizeof(tot_s), (int32_t)Accu_GetTotalMilli());

        /* Без %f: newlib-nano; все milli-значения с точкой (37.280 / 1.900). */
        Dbg_Printf("[C],wfwd_g=%ld,wrev_g=%ld,wavg_g=%ld,wnet_g=%ld,p_mm_milli=%s,tlc_mc=%s,tsrc=%s,tb6_mc=%s,tb7_mc=%s,tb8_mc=%s,tare_g=%ld,int_mm_min_milli=%s,rt_mm_milli=%s,nrt_mm_milli=%s,tot_mm_milli=%s,dev=%ld,heat=%ld,ok=%u,flags=0x%04X,filt_n=%u,stale=%u,\r\n",
            (long)w->w_fwd_g, (long)w->w_rev_g, (long)w->w_avg_g, (long)w->w_net_g,
            pmm_s,
            tlc_s, Temperature_GetSourceName(),
            tb6_s, tb7_s, tb8_s,
            (long)tare_g,
            int_s, rt_s, nrt_s, tot_s,
            (long)Status_GetDevice(), (long)Status_GetHeater(),
            (unsigned)w->accepted, (unsigned)w->flags,
            (unsigned)w->filter_n, (unsigned)w->stale);
    }
    Cache_EndBlock(SC_BLOCK_C);

    Cache_BeginBlock(SC_BLOCK_K);
    {
        const ConfigCalib_t *cal = Config_GetCalib();
        uint8_t cal_valid = ((cal != NULL) && (cal->valid != 0U)) ? 1U : 0U;

        if (cal == NULL) {
            Dbg_Printf("[K],cal=0,off22=0x000000,fs22=0x000000,off23=0x000000,fs23=0x000000,off6=0x000000,fs6=0x000000,off7=0x000000,fs7=0x000000,off8=0x000000,fs8=0x000000,\r\n");
        } else {
            Dbg_Printf("[K],cal=%u,off22=0x%06lX,fs22=0x%06lX,off23=0x%06lX,fs23=0x%06lX,off6=0x%06lX,fs6=0x%06lX,off7=0x%06lX,fs7=0x%06lX,off8=0x%06lX,fs8=0x%06lX,\r\n",
                (unsigned)cal_valid,
                (unsigned long)(cal->d22_off & 0xFFFFFFU), (unsigned long)(cal->d22_fs & 0xFFFFFFU),
                (unsigned long)(cal->d23_off & 0xFFFFFFU), (unsigned long)(cal->d23_fs & 0xFFFFFFU),
                (unsigned long)(cal->b6_off & 0xFFFFFFU),  (unsigned long)(cal->b6_fs & 0xFFFFFFU),
                (unsigned long)(cal->b7_off & 0xFFFFFFU),  (unsigned long)(cal->b7_fs & 0xFFFFFFU),
                (unsigned long)(cal->b8_off & 0xFFFFFFU),  (unsigned long)(cal->b8_fs & 0xFFFFFFU));
        }
    }
    Cache_EndBlock(SC_BLOCK_K);

    Cache_BeginBlock(SC_BLOCK_H);
    Dbg_Printf("[H],impl=0,\r\n");
    Cache_EndBlock(SC_BLOCK_H);

    s_capture = 0U;
    s_cache_builds++;
}

uint32_t SuperCycle_GetCacheBuilds(void) { return s_cache_builds; }

/* Буфер готового ответа. Статический — пригоден для передачи по DMA. */
const char *SuperCycle_GetRawCache(uint16_t *len)
{
    if (len != NULL) { *len = s_raw_len; }
    return s_raw_cache;
}

/* Срез одного блока диагностики (без копирования, внутри s_raw_cache). */
const char *SuperCycle_GetRawBlock(uint8_t block, uint16_t *len)
{
    if ((block >= SC_BLOCK_COUNT) || (s_block_present[block] == 0U)) {
        if (len != NULL) { *len = 0U; }
        return NULL;
    }
    if (len != NULL) { *len = s_block_len[block]; }
    return &s_raw_cache[s_block_off[block]];
}

/* Переопределение слабого хука из ad7799.c: в паузах ожидания АЦП
   принимаем и разбираем команды, не прерывая измерение. */
void AD7799_PollHook(void)
{
    uint8_t  rx_buf[16];
    uint16_t rx_n = USB_FT232_Receive(rx_buf, (uint16_t)sizeof(rx_buf));
    if (rx_n > 0U) { Proto_RxPush(PROTO_PORT_USB, rx_buf, rx_n); }
    Proto_Task();
}

/* Task_LED, ТЗ 2.10.2. Переедет в App/System/sys_led.c на Этапе 7. */
static void Task_Led(void)
{
    static uint8_t s_div10 = 0U;

    s_div10++;
    if (s_div10 >= 10U) { s_div10 = 0U; }

    BSP_LED_V15_Set((USB_FT232_GetState() == USB_CONNECTED) ? 1U : 0U);

    if (s_meas_active != 0U) {
        BSP_LED_V16_Toggle();                          /* идёт измерение */
    } else {
        BSP_LED_V16_Set((s_div10 == 0U) ? 1U : 0U);    /* «сердцебиение» 1 Гц */
    }
}

uint32_t SuperCycle_GetCycleCount(void) { return s_cycle_count; }

uint32_t SuperCycle_GetMaxLoopUs(void)
{
    return s_max_cycles / (SystemCoreClock / 1000000U);
}
