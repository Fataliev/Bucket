#include "proto_parser.h"
#include "cmd_usb.h"
#include "platform_tick.h"
#include "usb_ft232.h"
#include "periph_usart.h"
#include "bsp_gpio.h"
#include "proto_iface.h"
#include "proto_ascii.h"
#include "proto_sdi12.h"
#include "status.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define PROTO_LINE_MAX    64U
#define PROTO_TX_MAX      192U
#define PROTO_PORT_COUNT  2U
#define PROTO_QUEUE_LEN     8U    /* готовых кадров на порт; 2*8*64 = 1024 Б RAM */
#define PROTO_LINE_IDLE_MS   50U   /* закрытие кадра по паузе, если нет CR/LF */
#define PROTO_DEBUG_FRAME   0   /* ВРЕМЕННО: дамп принятого кадра, снять после отладки */

#define PROTO_EXT_TX_MAX    512U /* буфер DMA-передачи EXT (>= текста HELP) */
#define PROTO_EXT_RX_MAX    128U /* кольцевой буфер приёма USART3 */
#define PROTO_EXT_IFACE     1U   /* 1 = RS-485 2 провода, 2 = 4 провода */
#define PROTO_MIRROR_EXT    1U   /* ВРЕМЕННО: дублировать ответы USB в RS-485 */

typedef struct {
    char     line[PROTO_LINE_MAX];        /* собираемый кадр */
    uint16_t len;
    uint8_t  overflow;
    uint32_t last_ms;
    /* Очередь готовых кадров: SPSC, без блокировок.
       q_tail меняет только производитель, q_head — только потребитель. */
    char             q[PROTO_QUEUE_LEN][PROTO_LINE_MAX];
    volatile uint8_t q_head;
    volatile uint8_t q_tail;
    uint32_t         q_lost;              /* кадры, потерянные из-за переполнения */
} Proto_Rx_t;

typedef struct {
    const char *name;
    void (*handler)(Proto_Port_t port, const char *args);
} Proto_Cmd_t;

static Proto_Rx_t         s_rx[PROTO_PORT_COUNT];
static Proto_SendString_t s_send[PROTO_PORT_COUNT];
static char               s_addr = '0';
static char               s_tx[PROTO_TX_MAX];
static uint8_t            s_msb_seen   = 0U; /* принят байт с bit7=1 на USB */
static uint8_t            s_msb_warned = 0U; /* предупреждение выдано один раз */
static char               s_line[PROTO_TX_MAX];     /* строка + CRLF одной посылкой */
static char               s_ext_tx[PROTO_EXT_TX_MAX]; /* стабильный буфер под DMA */
static uint8_t            s_ext_rx[PROTO_EXT_RX_MAX]; /* кольцевой приём USART3 */

/* Единая таблица команд для USB и EXT. Расширяется без правки парсера. */
static const Proto_Cmd_t s_cmds[] = {
    { "RK",   CmdUsb_RK  },
    { "RK0",  CmdUsb_RK0 },
    { "RK1",  CmdUsb_RK1 },
    { "RK2",  CmdUsb_RK2 },
    { "RK3",  CmdUsb_RK3 },
    { "TARE", CmdUsb_Tare },
    { "ACC",  CmdUsb_Acc },
    { "TILT", CmdUsb_Tilt },
    { "COMPASS", CmdUsb_Mag },
    { "HELP", CmdUsb_Help },
};

static void Proto_QueuePush(Proto_Rx_t *r);
void Proto_BindUsb(Proto_SendString_t send) { s_send[PROTO_PORT_USB] = send; }
void Proto_BindExt(Proto_SendString_t send) { s_send[PROTO_PORT_EXT] = send; }
void Proto_SetAddress(char addr)            { s_addr = addr; }
char Proto_GetAddress(void)                 { return s_addr; }


/* Единая точка выдачи. USB — блокирующая передача (сервисный канал),
   EXT — DMA со статического буфера: DMA читает память после возврата. */
static void Proto_TxRaw(Proto_Port_t port, const uint8_t *data, uint16_t len)
{
    if ((data == NULL) || (len == 0U)) { return; }

    if (port == PROTO_PORT_USB) {
        (void)USB_FT232_Transmit(data, len);
    } else {
        if (Status_ExtBlocked() != 0U) { return; }   /* 5-мин блокировка (ТЗ 2.4.3) */
        if (len > PROTO_EXT_TX_MAX) { len = PROTO_EXT_TX_MAX; }
        if (USART_IsTxBusy(USART3) != 0U) { return; }   /* передатчик занят */
        memcpy(s_ext_tx, data, len);
        (void)USART_Transmit_DMA(USART3, (uint8_t *)s_ext_tx, len);
    }
}

/* Коллбэк IDLE USART3 (контекст прерывания): только складываем байты
   в очередь парсера. Разбор — в главном цикле, очереди SPSC достаточно. */
static void Proto_ExtRxIdle(const uint8_t *data, uint16_t len)
{
    Proto_RxPush(PROTO_PORT_EXT, data, len);
}

/* Запуск внешнего интерфейса. Вызывать ПОСЛЕ MX_USART3_UART_Init()
   и USART_Platform_Init(). */
void Proto_ExtInit(void)
{
    /* Направление трансивера D7 и режим DE — до включения передатчика. */
    BSP_RS485_DirectionInit(PROTO_EXT_IFACE);
    USART_SetDeMode((PROTO_EXT_IFACE == 1U) ? 1U : 0U);

    /* Приёмник/передатчик USART3 включаем явно, как сделано для USART1. */
    LL_USART_EnableDirectionTx(USART3);
    LL_USART_EnableDirectionRx(USART3);
    LL_USART_Enable(USART3);

    USART_SetRxIdleCallback(USART3, Proto_ExtRxIdle);
    USART_StartRxDma(USART3, s_ext_rx, (uint16_t)sizeof(s_ext_rx));

    /* Применить настройки интерфейса из EEPROM (по умолчанию RS-485 2 провода,
       ASCII 9600 8N1; если в EEPROM сохранено иное — оно и применится). */
    Proto_Iface_Init();
    Proto_Ascii_Init();
    Proto_Sdi12_Init();
}

void Proto_SendString(Proto_Port_t port, const char *s)
{
    uint16_t n;
    if (((uint8_t)port >= PROTO_PORT_COUNT) || (s == NULL)) { return; }
    n = (uint16_t)strlen(s);
    Proto_TxRaw(port, (const uint8_t *)s, n);
#if (PROTO_MIRROR_EXT != 0)
    if (port == PROTO_PORT_USB) { Proto_TxRaw(PROTO_PORT_EXT, (const uint8_t *)s, n); }
#endif
}

/* Строка + CRLF одной посылкой: вторая DMA-передача была бы отбита
   по занятости передатчика. */
void Proto_SendLine(Proto_Port_t port, const char *s)
{
    uint16_t n;
    if (((uint8_t)port >= PROTO_PORT_COUNT) || (s == NULL)) { return; }
    n = (uint16_t)strlen(s);
    if (n > (PROTO_TX_MAX - 3U)) { n = PROTO_TX_MAX - 3U; }
    memcpy(s_line, s, n);
    s_line[n]      = '\r';
    s_line[n + 1U] = '\n';
    s_line[n + 2U] = '\0';
    Proto_SendString(port, s_line);
}

void Proto_Printf(Proto_Port_t port, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(s_tx, PROTO_TX_MAX, fmt, ap);
    va_end(ap);
    Proto_SendString(port, s_tx);
}

/* Постановка собранного кадра в очередь. Вызывается из контекста приёма. */
static void Proto_QueuePush(Proto_Rx_t *r)
{
    uint8_t next = (uint8_t)((r->q_tail + 1U) % PROTO_QUEUE_LEN);
    if (next == r->q_head) {          /* очередь полна */
        r->q_lost++;
        return;
    }
    memcpy(r->q[r->q_tail], r->line, (size_t)r->len + 1U);
    r->q_tail = next;
}


void Proto_RxByte(Proto_Port_t port, uint8_t byte)
{
    Proto_Rx_t *r;
    if ((uint8_t)port >= PROTO_PORT_COUNT) { return; }
    r = &s_rx[port];

    /* Протокол текстовый, 7-битный ASCII. В режиме 7E1 старший бит —
       чётность; LL её не срезает (в отличие от HAL), поэтому срезаем сами. */
    if ((port == PROTO_PORT_USB) && ((byte & 0x80U) != 0U)) { s_msb_seen = 1U; }
    byte &= 0x7FU;

    r->last_ms = GetTick();

    /* Конец кадра: CR/LF (терминал, ASCII) либо '!' (SDI-12). */
    if ((byte == (uint8_t)'\r') || (byte == (uint8_t)'\n') || (byte == (uint8_t)'!')) {
        if ((byte == (uint8_t)'!') && (r->len < (PROTO_LINE_MAX - 1U))) {
            r->line[r->len] = '!';
            r->len++;
        }
        if (r->len > 0U) {
            r->line[r->len] = '\0';
            if (r->overflow == 0U) { Proto_QueuePush(r); }
            r->len      = 0U;
            r->overflow = 0U;
        }
        return;
    }

    if (r->len < (PROTO_LINE_MAX - 1U)) {
        r->line[r->len] = (char)byte;
        r->len++;
    } else {
        r->overflow = 1U;
    }
}

void Proto_RxPush(Proto_Port_t port, const uint8_t *data, uint16_t len)
{
    uint16_t i;
    if (data == NULL) { return; }
    for (i = 0U; i < len; i++) { Proto_RxByte(port, data[i]); }
}


/* Регистронезависимое сравнение: сервисные команды допускают "RK" и "rk". */
static uint8_t Proto_StrEq(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        char ca = *a;
        char cb = *b;
        if ((ca >= 'a') && (ca <= 'z')) { ca = (char)(ca - 'a' + 'A'); }
        if ((cb >= 'a') && (cb <= 'z')) { cb = (char)(cb - 'a' + 'A'); }
        if (ca != cb) { return 0U; }
        a++; b++;
    }
    return ((*a == '\0') && (*b == '\0')) ? 1U : 0U;
}


static void Proto_Dispatch(Proto_Port_t port, char *line)
{
    char    *cmd;
    char    *end;
    char    *args;
    uint16_t i;

    /* ТЗ 2.4.3: после подключения USB (DTR# LOW) SDI-12/RS-485 молчат ~5 минут. */
    if ((port == PROTO_PORT_EXT) && (Status_ExtBlocked() != 0U)) { return; }

#if (PROTO_DEBUG_FRAME != 0)
    /* ВРЕМЕННО: точный состав кадра до любой обработки. */
    {
        char     dbg[80];
        uint16_t k;
        uint16_t ln  = (uint16_t)strlen(line);
        uint16_t cap = (ln > 16U) ? 16U : ln;
        uint16_t pos = 0U;
        for (k = 0U; k < cap; k++) {
            pos += (uint16_t)snprintf(&dbg[pos], sizeof(dbg) - pos,
                                      "%02X ", (unsigned)(uint8_t)line[k]);
        }
        dbg[pos] = '\0';
        Proto_Printf(port, "[D] len=%u hex=%s\r\n", (unsigned)ln, dbg);
    }
#endif

    /* 0. SDI-12 (строки с '!') и RS-485 ASCII (Pluvio):
          M/E/MCRC/ECRC/RPT/R/W/S/I. Вызываем ДО обрезки, чтобы сохранить
          разделитель-пробел; ASCII строки с '!' игнорирует. */
    if (Proto_Sdi12_Handle(port, line) != 0U) { return; }
    if (Proto_Ascii_Handle(port, line) != 0U) { return; }

    /* 1. Обрезаем обрамление: все символы <= 0x20 (CR, LF, TAB, пробел, NUL)
          и завершающий '!' в стиле SDI-12. */
    cmd = line;
    while ((*cmd != '\0') && ((uint8_t)*cmd <= 0x20U)) { cmd++; }
    end = cmd + strlen(cmd);
    while ((end > cmd) &&
           (((uint8_t)*(end - 1U) <= 0x20U) || (*(end - 1U) == '!'))) {
        end--;
        *end = '\0';
    }
    if (*cmd == '\0') { return; }

    /* 2. Аргументы отделяем первым пробелом. */
    args = strchr(cmd, ' ');
    if (args != NULL) { *args = '\0'; args++; }
    else { args = (char *)""; }

    /* 3. Поиск в единой таблице. Второй проход — без ведущего символа адреса
          ("0RK" -> "RK"), чтобы разбор не зависел от значения s_addr. */
    for (i = 0U; i < (uint16_t)(sizeof(s_cmds) / sizeof(s_cmds[0])); i++) {
        uint8_t hit = Proto_StrEq(cmd, s_cmds[i].name);
        if ((hit == 0U) && (cmd[1] != '\0')) {
            hit = Proto_StrEq(&cmd[1], s_cmds[i].name);
        }
        if (hit != 0U) {
            s_cmds[i].handler(port, args);
            return;
        }
    }

    /* На внешней шине молчим (SDI-12), на USB — диагностика. */
    if (port == PROTO_PORT_USB) { Proto_SendLine(port, "[E] unknown cmd"); }
}


void Proto_Task(void)
{
    uint8_t  p;
    uint32_t now = GetTick();

    if ((s_msb_seen != 0U) && (s_msb_warned == 0U)) {
        s_msb_warned = 1U;
        Proto_SendLine(PROTO_PORT_USB, "[W] bit7=1: set USB console to 115200 8N1");
    }
    s_msb_seen = 0U;

    for (p = 0U; p < PROTO_PORT_COUNT; p++) {
        Proto_Rx_t *r = &s_rx[p];

        /* Терминал может не присылать CR/LF — закрываем кадр по паузе. */
        /* Закрытие по паузе — только USB. Для EXT сборочный буфер
                  принадлежит прерыванию IDLE, главный цикл его не трогает. */
               if ((p == (uint8_t)PROTO_PORT_USB) && (r->len > 0U) &&
                   ((uint32_t)(now - r->last_ms) >= PROTO_LINE_IDLE_MS)) {
            r->line[r->len] = '\0';
            if (r->overflow == 0U) { Proto_QueuePush(r); }
            r->len      = 0U;
            r->overflow = 0U;
        }

        /* Разбираем ВСЮ очередь, а не один кадр. */
        while (r->q_head != r->q_tail) {
            Proto_Dispatch((Proto_Port_t)p, r->q[r->q_head]);
            r->q_head = (uint8_t)((r->q_head + 1U) % PROTO_QUEUE_LEN);
        }
    }
}

uint32_t Proto_GetLostCount(Proto_Port_t port)
{
    if ((uint8_t)port >= PROTO_PORT_COUNT) { return 0U; }
    return s_rx[port].q_lost;
}

void Proto_SendBuf(Proto_Port_t port, const uint8_t *data, uint16_t len)
{
    Proto_TxRaw(port, data, len);
#if (PROTO_MIRROR_EXT != 0)
    if (port == PROTO_PORT_USB) { Proto_TxRaw(PROTO_PORT_EXT, data, len); }
#endif
}

