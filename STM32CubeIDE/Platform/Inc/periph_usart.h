#ifndef PERIPH_USART_H
#define PERIPH_USART_H

#include <stdint.h>
#include "stm32f1xx_ll_usart.h"
#include "stm32f1xx_ll_dma.h"

// Идентификаторы USART для удобства
typedef enum {
    UART_PORT_1 = 1, // USB (FT232)
    UART_PORT_2 = 2, // 1-Wire
    UART_PORT_3 = 3  // RS-485 / SDI-12
} UART_Port_t;

// Инициализация оберток
void USART_Platform_Init(void);

// Блокирующая отправка (для отладки или коротких команд)
void USART_Transmit_Blocking(USART_TypeDef *USARTx, uint8_t *data, uint16_t len);

// Асинхронная отправка через DMA
// Возвращает 1, если отправка запущена, 0 - если занято
uint8_t USART_Transmit_DMA(USART_TypeDef *USARTx, uint8_t *data, uint16_t len);

// Проверка, занят ли передатчик DMA
uint8_t USART_IsTxBusy(USART_TypeDef *USARTx);

// Включение прерывания по IDLE (для приема команд SDI-12/RS-485)
void USART_EnableIdleIT(USART_TypeDef *USARTx);

/* Runtime-переконфигурация USART3: скорость, длина слова и чётность
   (LL_USART_DATAWIDTH_8B/9B, LL_USART_PARITY_NONE/EVEN/ODD). 7E1 = 8B+EVEN. */
void USART3_SetConfig(uint32_t baud, uint32_t data_width, uint32_t parity);

void USART1_TX_DMA_IRQHandler(void);
void USART2_TX_DMA_IRQHandler(void);
void USART3_TX_DMA_IRQHandler(void);

/* --- Приём USART3 по DMA + IDLE (SDI-12 / RS-485) ---
   Коллбэк конца посылки. Из-за кольцевого буфера данные могут прийти
   двумя сегментами — вызывается до двух раз на одну посылку.
   ВАЖНО: вызов происходит в контексте прерывания USART3. */
typedef void (*USART_RxIdleCb_t)(const uint8_t *data, uint16_t len);

void USART_StartRxDma(USART_TypeDef *USARTx, uint8_t *buf, uint16_t size);
void USART_SetRxIdleCallback(USART_TypeDef *USARTx, USART_RxIdleCb_t cb);
void USART_SetDeMode(uint8_t on);   /* 1 = RS-485 2 провода, DE управляется */
void USART3_EXT_IRQHandler(void);   /* IDLE (приём) + TC (конец передачи) */


#endif // PERIPH_USART_H
