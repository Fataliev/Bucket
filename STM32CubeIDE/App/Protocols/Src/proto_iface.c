#include "proto_iface.h"
#include "periph_usart.h"
#include "bsp_gpio.h"
#include "config_store.h"
#include "proto_parser.h"

static const uint32_t s_baud_table[PROTO_BAUD_IDX_MAX + 1U] = {
    1200U, 2400U, 4800U, 9600U, 19200U, 57600U, 115200U
};

static uint8_t s_line  = (uint8_t)PROTO_LINE_RS485_2W;
static uint8_t s_proto = (uint8_t)PROTO_PROTO_ASCII;
static uint8_t s_baud  = PROTO_BAUD_IDX_DEFAULT;
static uint8_t s_inited = 0U;

uint32_t Proto_Iface_BaudByIdx(uint8_t idx)
{
    if (idx > PROTO_BAUD_IDX_MAX) { idx = PROTO_BAUD_IDX_DEFAULT; }
    return s_baud_table[idx];
}

uint32_t Proto_Iface_GetBaud(void)
{
    return Proto_Iface_BaudByIdx(s_baud);
}

uint8_t Proto_Iface_GetLine(void)  { return s_line; }
uint8_t Proto_Iface_GetProto(void) { return s_proto; }
uint8_t Proto_Iface_GetBaudIdx(void) { return s_baud; }

/* Применение настроек к железу:
   - направление трансивера (DE/~RE) по типу линии;
   - формат USART3: SDI-12 -> 1200 7E1 (8 бит данных + чётность),
     ASCII -> скорость из таблицы, 8N1. */
void Proto_Iface_Apply(void)
{
    if (s_line == (uint8_t)PROTO_LINE_RS485_4W) {
        BSP_RS485_DirectionInit(2U);   /* PB13 = 1 (DE), PB14 = 0 (~RE) */
        USART_SetDeMode(0U);           /* направление постоянно на передачу */
    } else {
        BSP_RS485_DirectionInit(1U);   /* старт с приёма */
        USART_SetDeMode(1U);           /* DE управляется по передаче */
    }

    if (s_proto == (uint8_t)PROTO_PROTO_ASCII) {
        USART3_SetConfig(Proto_Iface_BaudByIdx(s_baud),
                         LL_USART_DATAWIDTH_8B,
                         LL_USART_PARITY_NONE);
    } else {
        USART3_SetConfig(1200U,
                         LL_USART_DATAWIDTH_8B,
                         LL_USART_PARITY_EVEN);
    }
    s_inited = 1U;
}

void Proto_Iface_Init(void)
{
    const AppConfig_t *cfg;

    /* Настройки интерфейса хранятся в M24C64; при пустой/битой EEPROM
       Config_Load() подставит заводские значения. */
    Config_Load();
    cfg = Config_Get();

    s_line  = (cfg->line <= (uint8_t)PROTO_LINE_RS485_4W) ? cfg->line
                                                           : (uint8_t)PROTO_LINE_RS485_2W;
    s_proto = (cfg->proto <= (uint8_t)PROTO_PROTO_ASCII) ? cfg->proto
                                                         : (uint8_t)PROTO_PROTO_ASCII;
    s_baud  = (cfg->baud <= PROTO_BAUD_IDX_MAX) ? cfg->baud : PROTO_BAUD_IDX_DEFAULT;

    Proto_SetAddress(cfg->addr);
    Proto_Iface_Apply();
}

uint8_t Proto_Iface_SetLine(uint8_t line)
{
    if (line > (uint8_t)PROTO_LINE_RS485_4W) { return 0U; }
    s_line = line;
    if (s_inited != 0U) { Proto_Iface_Apply(); }
    return 1U;
}

uint8_t Proto_Iface_SetProto(uint8_t proto)
{
    if (proto > (uint8_t)PROTO_PROTO_ASCII) { return 0U; }
    s_proto = proto;
    if (s_inited != 0U) { Proto_Iface_Apply(); }
    return 1U;
}

uint8_t Proto_Iface_SetBaudIdx(uint8_t idx)
{
    if (idx > PROTO_BAUD_IDX_MAX) { return 0U; }
    s_baud = idx;
    if (s_inited != 0U) { Proto_Iface_Apply(); }
    return 1U;
}
