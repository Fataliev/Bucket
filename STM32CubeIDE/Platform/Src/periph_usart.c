#include "periph_usart.h"
#include "platform_tick.h"
#include "bsp_gpio.h"
#include "stm32f1xx_ll_rcc.h"
#include <stddef.h>          /* <-- для NULL */


/* USART1_TX = DMA1_Ch4, USART2_TX = DMA1_Ch7, USART3_TX = DMA1_Ch2 */
static volatile uint8_t tx1_busy = 0;
static volatile uint8_t tx2_busy = 0;
static volatile uint8_t tx3_busy = 0;

/* USART3_RX = DMA1_Ch3. Свободен: SPI1 работает без DMA (periph_spi.c). */
static uint8_t          *rx3_buf  = NULL; //вместо NULL можно использовать (void *)0
static uint16_t          rx3_size = 0U;
static uint16_t          rx3_last = 0U;
static USART_RxIdleCb_t  rx3_cb   = NULL;
static volatile uint8_t  s_de_mode = 0U;

/* MX_DMA_Init() включает только тактирование и NVIC, но НЕ настраивает каналы.
   Конфигурируем каналы здесь явно — это не зависит от регенерации CubeMX. */
static void DMA_ConfigTxChannel(uint32_t channel, USART_TypeDef *USARTx)
{
    LL_DMA_InitTypeDef dma_cfg = {0};

    LL_DMA_DisableChannel(DMA1, channel);

    dma_cfg.PeriphOrM2MSrcAddress  = (uint32_t)&USARTx->DR;
    dma_cfg.MemoryOrM2MDstAddress  = 0U;                       /* задаётся при отправке */
    dma_cfg.Direction              = LL_DMA_DIRECTION_MEMORY_TO_PERIPH;
    dma_cfg.Mode                   = LL_DMA_MODE_NORMAL;
    dma_cfg.NbData                 = 1U;                       /* задаётся при отправке */
    dma_cfg.PeriphOrM2MSrcIncMode  = LL_DMA_PERIPH_NOINCREMENT;
    dma_cfg.MemoryOrM2MDstIncMode  = LL_DMA_MEMORY_INCREMENT;
    dma_cfg.PeriphOrM2MSrcDataSize = LL_DMA_PDATAALIGN_BYTE;
    dma_cfg.MemoryOrM2MDstDataSize = LL_DMA_MDATAALIGN_BYTE;
    dma_cfg.Priority               = LL_DMA_PRIORITY_LOW;

    LL_DMA_Init(DMA1, channel, &dma_cfg);
}

static void DMA_ConfigRxChannel(uint32_t channel, USART_TypeDef *USARTx)
{
    LL_DMA_InitTypeDef c = {0};
    LL_DMA_DisableChannel(DMA1, channel);
    c.PeriphOrM2MSrcAddress  = (uint32_t)&USARTx->DR;
    c.MemoryOrM2MDstAddress  = 0U;
    c.Direction              = LL_DMA_DIRECTION_PERIPH_TO_MEMORY;
    c.Mode                   = LL_DMA_MODE_CIRCULAR;   /* приём не останавливается */
    c.NbData                 = 1U;
    c.PeriphOrM2MSrcIncMode  = LL_DMA_PERIPH_NOINCREMENT;
    c.MemoryOrM2MDstIncMode  = LL_DMA_MEMORY_INCREMENT;
    c.PeriphOrM2MSrcDataSize = LL_DMA_PDATAALIGN_BYTE;
    c.MemoryOrM2MDstDataSize = LL_DMA_MDATAALIGN_BYTE;
    c.Priority               = LL_DMA_PRIORITY_MEDIUM;
    LL_DMA_Init(DMA1, channel, &c);
}

void USART_SetRxIdleCallback(USART_TypeDef *USARTx, USART_RxIdleCb_t cb)
{
    if (USARTx == USART3) { rx3_cb = cb; }
}

void USART_SetDeMode(uint8_t on) { s_de_mode = (on != 0U) ? 1U : 0U; }

void USART_StartRxDma(USART_TypeDef *USARTx, uint8_t *buf, uint16_t size)
{
    if ((USARTx != USART3) || (buf == NULL) || (size == 0U)) { return; }
    rx3_buf  = buf;
    rx3_size = size;
    rx3_last = 0U;

    DMA_ConfigRxChannel(LL_DMA_CHANNEL_3, USART3);
    LL_DMA_ClearFlag_GI3(DMA1);
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_3, (uint32_t)buf);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_3, size);
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_3);
    LL_USART_EnableDMAReq_RX(USART3);
    USART_EnableIdleIT(USART3);
}

void USART_Platform_Init(void)
{
    tx1_busy = 0U;
    tx2_busy = 0U;
    tx3_busy = 0U;

    DMA_ConfigTxChannel(LL_DMA_CHANNEL_4, USART1);
    DMA_ConfigTxChannel(LL_DMA_CHANNEL_7, USART2);
    DMA_ConfigTxChannel(LL_DMA_CHANNEL_2, USART3);

    NVIC_SetPriority(DMA1_Channel4_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 6, 0));
    NVIC_EnableIRQ(DMA1_Channel4_IRQn);
    NVIC_SetPriority(DMA1_Channel7_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 6, 0));
    NVIC_EnableIRQ(DMA1_Channel7_IRQn);
    NVIC_SetPriority(DMA1_Channel2_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 1, 0));
    NVIC_EnableIRQ(DMA1_Channel2_IRQn);   /* в dma.c его нет — включаем сами */

    /* DMA1_Ch3 работает в кольцевом режиме БЕЗ прерываний: конец посылки
       определяет IDLE USART3. Обработчика DMA1_Channel3_IRQHandler нет —
       NVIC для него не включаем. */

    /* USART3: IDLE (конец команды) и TC (последний бит ушёл в линию).
       ТЗ 2.2.5: ответ SDI-12 должен начаться в пределах 100 мс. */
    NVIC_SetPriority(USART3_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 1, 0));
    NVIC_EnableIRQ(USART3_IRQn);


}

void USART_Transmit_Blocking(USART_TypeDef *USARTx, uint8_t *data, uint16_t len) {
    for (uint16_t i = 0; i < len; i++) {
        while (!LL_USART_IsActiveFlag_TXE(USARTx));
        LL_USART_TransmitData8(USARTx, data[i]);
    }
    while (!LL_USART_IsActiveFlag_TC(USARTx));
}

uint8_t USART_Transmit_DMA(USART_TypeDef *USARTx, uint8_t *data, uint16_t len) {
    if (len == 0U) return 0;

    if (USARTx == USART1) {
        if (tx1_busy) { return 0U; }
        tx1_busy = 1U;
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_4);
        LL_DMA_ClearFlag_GI4(DMA1);
        LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_4, (uint32_t)data);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_4, len);
        LL_DMA_EnableIT_TC(DMA1, LL_DMA_CHANNEL_4);
        LL_DMA_EnableIT_TE(DMA1, LL_DMA_CHANNEL_4);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_4);
        LL_USART_EnableDMAReq_TX(USART1);
    }
    else if (USARTx == USART2) {
        if (tx2_busy) return 0;
        tx2_busy = 1;
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_7);
        LL_DMA_ClearFlag_TC7(DMA1);
        LL_DMA_ClearFlag_TE7(DMA1);
        LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_7, (uint32_t)data);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_7, len);
        LL_DMA_EnableIT_TC(DMA1, LL_DMA_CHANNEL_7);
        LL_DMA_EnableIT_TE(DMA1, LL_DMA_CHANNEL_7);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_7);
        LL_USART_EnableDMAReq_TX(USART2);
    }
    else if (USARTx == USART3) {
        if (tx3_busy) return 0;
        tx3_busy = 1;
        /* 2 провода: поднимаем DE (PB13+PB14) до старта передачи.
           Снятие — по TC самого USART в USART3_EXT_IRQHandler(). */
        if (s_de_mode != 0U) { BSP_RS485_DE_Set(1U); }
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
        LL_DMA_ClearFlag_TC2(DMA1);
        LL_DMA_ClearFlag_TE2(DMA1);
        LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_2, (uint32_t)data);
        LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, len);
        LL_DMA_EnableIT_TC(DMA1, LL_DMA_CHANNEL_2);
        LL_DMA_EnableIT_TE(DMA1, LL_DMA_CHANNEL_2);
        LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);
        LL_USART_EnableDMAReq_TX(USART3);
    }
    else {
        return 0;
    }
    return 1;
}

/* --- Обработчики завершения TX-DMA (вызываются из platform_isr.c) ---
   TC = последний байт загнан в USART_DR. Для RS-485 снятие DE делать
   позже по флагу TC самого USART, а не по TC DMA. */

void USART1_TX_DMA_IRQHandler(void) {          /* DMA1, канал 4 */
    if (LL_DMA_IsActiveFlag_TC4(DMA1)) {
        LL_DMA_ClearFlag_TC4(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_4);
        tx1_busy = 0;
    }
    if (LL_DMA_IsActiveFlag_TE4(DMA1)) {
        LL_DMA_ClearFlag_TE4(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_4);
        tx1_busy = 0;
    }
}

void USART2_TX_DMA_IRQHandler(void) {          /* DMA1, канал 7 */
    if (LL_DMA_IsActiveFlag_TC7(DMA1)) {
        LL_DMA_ClearFlag_TC7(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_7);
        tx2_busy = 0;
    }
    if (LL_DMA_IsActiveFlag_TE7(DMA1)) {
        LL_DMA_ClearFlag_TE7(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_7);
        tx2_busy = 0;
    }
}

void USART3_TX_DMA_IRQHandler(void) {          /* DMA1, канал 2 */
    if (LL_DMA_IsActiveFlag_TC2(DMA1)) {
        LL_DMA_ClearFlag_TC2(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
        tx3_busy = 0;
        /* DMA закончил = байт в DR. Ждём TC USART: только тогда линия свободна. */
        if (s_de_mode != 0U) {
            LL_USART_ClearFlag_TC(USART3);
            LL_USART_EnableIT_TC(USART3);
        }
    }
    if (LL_DMA_IsActiveFlag_TE2(DMA1)) {
        LL_DMA_ClearFlag_TE2(DMA1);
        LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
        tx3_busy = 0;
        if (s_de_mode != 0U) { BSP_RS485_DE_Set(0U); }  /* авария: отпускаем линию */
    }

}

uint8_t USART_IsTxBusy(USART_TypeDef *USARTx) {
    if (USARTx == USART1) return tx1_busy;
    if (USARTx == USART2) return tx2_busy;
    if (USARTx == USART3) return tx3_busy;
    return 0;
}

void USART_EnableIdleIT(USART_TypeDef *USARTx) {
    LL_USART_ClearFlag_IDLE(USARTx);
    LL_USART_EnableIT_IDLE(USARTx);
}

/* Runtime-переконфигурация USART3: скорость, длина слова и чётность.
   Используется для переключения SDI-12 (1200 7E1) <-> RS-485 ASCII (8N1).
   Приём DMA перезапускается с начала кольцевого буфера. */
void USART3_SetConfig(uint32_t baud, uint32_t data_width, uint32_t parity)
{
    LL_RCC_ClocksTypeDef clocks;
    uint32_t pclk1;
    uint8_t  was_busy = tx3_busy;
    uint32_t t0 = GetTick();

    /* Не рвём текущую передачу: ждём окончания обмена DMA (не дольше 100 мс). */
    while ((tx3_busy != 0U) && ((uint32_t)(GetTick() - t0) < 100U)) { }
    if (was_busy != 0U) {
        t0 = GetTick();
        while ((LL_USART_IsActiveFlag_TC(USART3) == 0U) &&
               ((uint32_t)(GetTick() - t0) < 5U)) { }
        LL_USART_DisableIT_TC(USART3);
        LL_USART_ClearFlag_TC(USART3);
        if (s_de_mode != 0U) { BSP_RS485_DE_Set(0U); }
    }

    /* Останавливаем приём DMA и IDLE до смены формата кадра. */
    LL_USART_DisableIT_IDLE(USART3);
    LL_USART_DisableDMAReq_RX(USART3);
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_3);
    LL_USART_Disable(USART3);

    LL_RCC_GetSystemClocksFreq(&clocks);
    pclk1 = clocks.PCLK1_Frequency;

    LL_USART_SetBaudRate(USART3, pclk1, baud);
    LL_USART_SetDataWidth(USART3, data_width);
    LL_USART_SetParity(USART3, parity);
    LL_USART_SetStopBitsLength(USART3, LL_USART_STOPBITS_1);
    LL_USART_SetTransferDirection(USART3, LL_USART_DIRECTION_TX_RX);
    LL_USART_SetHWFlowCtrl(USART3, LL_USART_HWCONTROL_NONE);
    LL_USART_ConfigAsyncMode(USART3);

    /* Сбрасываем флаги/байты, принятые на старой скорости. */
    (void)USART3->SR;
    (void)USART3->DR;
    LL_USART_ClearFlag_TC(USART3);

    LL_USART_Enable(USART3);

    if (rx3_buf != NULL) {
        USART_StartRxDma(USART3, rx3_buf, rx3_size);
    } else {
        USART_EnableIdleIT(USART3);
    }
}

/* Вызывается из USART3_IRQHandler() в platform_isr.c.
   IDLE — конец посылки; TC — последний бит ответа ушёл, снимаем DE. */
void USART3_EXT_IRQHandler(void)
{
    if (LL_USART_IsActiveFlag_IDLE(USART3) != 0U) {
        LL_USART_ClearFlag_IDLE(USART3);
        if ((rx3_buf != NULL) && (rx3_cb != NULL)) {
            uint16_t pos = (uint16_t)(rx3_size - LL_DMA_GetDataLength(DMA1, LL_DMA_CHANNEL_3));
            if (pos != rx3_last) {
                if (pos > rx3_last) {
                    rx3_cb(&rx3_buf[rx3_last], (uint16_t)(pos - rx3_last));
                } else {
                    rx3_cb(&rx3_buf[rx3_last], (uint16_t)(rx3_size - rx3_last));
                    if (pos > 0U) { rx3_cb(&rx3_buf[0], pos); }
                }
                rx3_last = pos;
            }
        }
    }

    if ((LL_USART_IsEnabledIT_TC(USART3) != 0U) && (LL_USART_IsActiveFlag_TC(USART3) != 0U)) {
        LL_USART_ClearFlag_TC(USART3);
        LL_USART_DisableIT_TC(USART3);
        BSP_RS485_DE_Set(0U);            /* переводим D7 в приём */
    }
}


