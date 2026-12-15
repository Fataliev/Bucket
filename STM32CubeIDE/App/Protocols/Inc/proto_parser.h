#ifndef PROTO_PARSER_H
#define PROTO_PARSER_H

#include <stdint.h>
#include "stm32f1xx.h"

/* Единый протокол для всех интерфейсов.
   USB  — USART1 (FT232RL), сервисный канал.
   EXT  — USART3 (SDI-12 / RS-485 2 или 4 провода, выбирается конфигурацией).
   Аппаратного управления D7/D12/D13 нет: транспорт — обычный UART. */
typedef enum {
    PROTO_PORT_USB = 0,
    PROTO_PORT_EXT = 1
} Proto_Port_t;

/* Функция вывода строки в конкретный транспорт (регистрируется при инициализации). */
typedef void (*Proto_SendString_t)(const char *s);

void Proto_Init(void);
void Proto_BindUsb(Proto_SendString_t send);
void Proto_BindExt(Proto_SendString_t send);

/* Адрес SDI-12, по умолчанию '0' (руководство Pluvio2, гл. 5.10). */
void Proto_SetAddress(char addr);
char Proto_GetAddress(void);

/* Приём: вызывается из платформенного коллбэка/обработчика IDLE. */
void Proto_RxByte(Proto_Port_t port, uint8_t byte);
void Proto_RxPush(Proto_Port_t port, const uint8_t *data, uint16_t len);

/* Обработка завершённых строк. Вызывается каждый проход главного цикла. */
void Proto_Task(void);

/* Ответ строго в тот порт, откуда пришла команда. */
void Proto_SendString(Proto_Port_t port, const char *s);
void Proto_SendLine(Proto_Port_t port, const char *s);
void Proto_Printf(Proto_Port_t port, const char *fmt, ...);
/* Выдача готового буфера одной посылкой. Для EXT будет TX DMA + DE. */
void Proto_SendBuf(Proto_Port_t port, const uint8_t *data, uint16_t len);
/* диагностика потерь кадров */
uint32_t Proto_GetLostCount(Proto_Port_t port);


/* Коллбэк конца приёма (IDLE). Данные могут прийти двумя сегментами
   из-за кольцевого буфера — вызывается до двух раз на посылку. */
typedef void (*USART_RxIdleCb_t)(const uint8_t *data, uint16_t len);

void     USART_StartRxDma(USART_TypeDef *USARTx, uint8_t *buf, uint16_t size);
void     USART_SetRxIdleCallback(USART_TypeDef *USARTx, USART_RxIdleCb_t cb);
void     USART_SetDeMode(uint8_t on);   /* 1 = 2-проводный RS-485, DE управляется */
void     USART3_EXT_IRQHandler(void);   /* IDLE (приём) + TC (конец передачи) */
void	 Proto_ExtInit(void);   /* запуск USART3: DE, RX DMA, коллбэк IDLE */

#endif /* PROTO_PARSER_H */
