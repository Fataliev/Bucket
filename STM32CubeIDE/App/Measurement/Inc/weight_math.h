#ifndef WEIGHT_MATH_H
#define WEIGHT_MATH_H

#include <stdint.h>
#include "measure_fsm.h"

/* Биты Device Status (таблица 17 ТЗ), формируемые модулем веса. */
#define WEIGHT_DEV_JUMP       0x0010U   /* +16  изменение веса вне диапазона (>12 мм/6 с) */
#define WEIGHT_DEV_UNSTABLE   0x0040U   /* +64  нестабильное измерение веса */
#define WEIGHT_DEV_INVALID    0x0080U   /* +128 некорректное измерение веса */
#define WEIGHT_DEV_BELOW_MIN  0x0100U   /* +256 вес ниже минимума (насыщение кода) */
#define WEIGHT_DEV_ABOVE_MAX  0x0200U   /* +512 вес выше максимума (насыщение кода) */

/* Состояние обработчика веса. Вес внутренне в граммах, осадки в тысячных мм. */
typedef struct {
    int32_t  w_fwd_g;         /* W_fwd, г                                   */
    int32_t  w_rev_g;         /* W_rev (после инверсии знака), г            */
    int32_t  w_avg_g;         /* (W_fwd + W_rev) / 2, г                     */
    int32_t  w_net_g;         /* W_avg - TareOffset, г                      */
    int32_t  p_mm_milli;      /* уровень ведра, тысячные мм (W_net / 20 г)  */
    int32_t  delta_mm_milli;  /* принятая положительная дельта, тысячные мм */
    int32_t  tlc_c_milli;     /* температура тензодатчика, тысячные °C      */
    uint16_t flags;           /* биты WEIGHT_DEV_* (текущий цикл)         */
    uint8_t  accepted;        /* 1 = измерение принято как достоверное      */
    uint8_t  emptying;        /* 1 = в этом цикле обнаружено опорожнение    */
    uint8_t  calibrated;      /* 1 = есть калибровка/тара (в ОЗУ)             */
    uint8_t  filter_n;        /* отсчётов в окне фильтра (0..10)            */
    uint8_t  stale;           /* циклов подряд без принятого измерения      */
} WeightState_t;

void                   Weight_Init(void);
void                   Weight_Update(const MeasureResult_t *r);
const WeightState_t   *Weight_Get(void);
uint8_t                Weight_GetTareValue(int32_t *tare_g); /* 1 = есть принятый цикл  */
void                   Weight_ApplyTare(int32_t value);      /* применить тару (wnet=0) */
void                   Weight_ReloadCalib(void);             /* перечитать тару из ОЗУ   */

#endif /* WEIGHT_MATH_H */
