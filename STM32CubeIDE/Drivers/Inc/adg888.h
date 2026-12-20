#ifndef ADG888_H
#define ADG888_H

#include "main.h"

// Состояния ключей ADG888 (плата v0.0).
// Имена отражают фазы измерения в measure_fsm.c, а не направление тока:
//   FORWARD = PB5 LOW  -> к тензодатчику подключён D23 (фаза W_REV);
//   REVERSE = PB5 HIGH -> к тензодатчику подключён D22 (фаза W_FWD).
typedef enum {
    ADG888_POLARITY_FORWARD = 0,  // PB5 = 0: активен D23 (фаза D23 / W_REV)
    ADG888_POLARITY_REVERSE = 1   // PB5 = 1: активен D22 (фаза D22 / W_FWD)
} ADG888_Polarity_t;

// Инициализация драйвера (установка безопасного состояния)
void ADG888_Init(void);

// Установка полярности
void ADG888_SetPolarity(ADG888_Polarity_t polarity);

// Получение текущей полярности
ADG888_Polarity_t ADG888_GetPolarity(void);

// Быстрые inline-функции для критичных по времени участков
static inline void ADG888_Forward(void) {
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
}

static inline void ADG888_Reverse(void) {
    ADG888_SetPolarity(ADG888_POLARITY_REVERSE);
}

#endif // ADG888_H
