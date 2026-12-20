#ifndef PROTO_IFACE_H
#define PROTO_IFACE_H

#include <stdint.h>

/* Тип последовательного интерфейса (aOCL):
   0 = SDI-12, 1 = RS-485 2 провода, 2 = RS-485 4 провода. */
typedef enum {
    PROTO_LINE_SDI12    = 0,
    PROTO_LINE_RS485_2W = 1,
    PROTO_LINE_RS485_4W = 2
} Proto_IfaceLine_t;

/* Протокол для RS-485 (aOCM): 0 = SDI-12, 1 = ASCII. */
typedef enum {
    PROTO_PROTO_SDI12 = 0,
    PROTO_PROTO_ASCII = 1
} Proto_IfaceProto_t;

/* Индексы скорости RS-485 ASCII (aOCR): 0 = 1200 ... 6 = 115200. */
#define PROTO_BAUD_IDX_DEFAULT  3U   /* 9600 бод */
#define PROTO_BAUD_IDX_MAX      6U

void     Proto_Iface_Init(void);
void     Proto_Iface_Apply(void);

uint8_t  Proto_Iface_GetLine(void);
uint8_t  Proto_Iface_GetProto(void);
uint8_t  Proto_Iface_GetBaudIdx(void);
uint32_t Proto_Iface_GetBaud(void);
uint32_t Proto_Iface_BaudByIdx(uint8_t idx);

/* Возвращают 1 при успешном изменении (значение в допустимом диапазоне). */
uint8_t  Proto_Iface_SetLine(uint8_t line);
uint8_t  Proto_Iface_SetProto(uint8_t proto);
uint8_t  Proto_Iface_SetBaudIdx(uint8_t idx);

#endif /* PROTO_IFACE_H */
