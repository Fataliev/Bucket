#include "adg888.h"
#include "bsp_gpio.h"

// Статическая переменная для хранения текущего состояния
static ADG888_Polarity_t current_polarity = ADG888_POLARITY_FORWARD;

// Плата v0.0, см. комментарий в adg888.h:
//   FORWARD (PB5=0) -> D23 к тензодатчику (фаза D23 / W_REV);
//   REVERSE (PB5=1) -> D22 к тензодатчику (фаза D22 / W_FWD).
void ADG888_Init(void) {
    // Безопасное состояние при сбросе: PB5=0, D23 к тензодатчику
    ADG888_SetPolarity(ADG888_POLARITY_FORWARD);
}

void ADG888_SetPolarity(ADG888_Polarity_t polarity) {
    if (polarity == ADG888_POLARITY_FORWARD) {
        // PB5 = 0: D23 подключён к тензодатчику, D22 к AGND (фаза D23)
        LL_GPIO_ResetOutputPin(SW_ADC_GPIO_Port, SW_ADC_Pin);/* PB5 = 0 */
    } else {
        // PB5 = 1: D22 подключён к тензодатчику, D23 к AGND (фаза D22)
        LL_GPIO_SetOutputPin(SW_ADC_GPIO_Port, SW_ADC_Pin);  /* PB5 = 1 */
    }
    current_polarity = polarity;
}

ADG888_Polarity_t ADG888_GetPolarity(void) {
    return current_polarity;
}
