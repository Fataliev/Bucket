#ifndef ACCU_LOGIC_H
#define ACCU_LOGIC_H

#include <stdint.h>
#include "weight_math.h"

#define ACCU_TOTAL_LIMIT_MILLI  500000L   /* 500.00 мм (таблица 15 ТЗ) */
#define ACCU_INTENSITY_MIN_MILLI 100L     /* 0.10 мм/мин (ТЗ 2.9.4) */

void    Accu_Init(void);
void    Accu_Update(const WeightState_t *w);

/* total_only = 0: сброс Accu RT/NRT и Accu NRT;
   total_only = 1: сброс Accu total NRT. */
void    Accu_Reset(uint8_t total_only);

int32_t Accu_GetIntensityMilli(void);   /* мм/мин, тысячные */
int32_t Accu_GetRtMilli(void);          /* мм, тысячные */
int32_t Accu_GetNrtMilli(void);         /* мм, тысячные */
int32_t Accu_GetTotalMilli(void);       /* мм, тысячные */

#endif /* ACCU_LOGIC_H */
