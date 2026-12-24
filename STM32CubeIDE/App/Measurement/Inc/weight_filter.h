#ifndef WEIGHT_FILTER_H
#define WEIGHT_FILTER_H

#include <stdint.h>

/* Скользящее среднее по 10 принятым циклам (10 x 6 с = 1 мин).
   Прогрев: mean(1), mean(2), ..., mean(10); далее окно скользит. */
#define WEIGHT_FILTER_WINDOW  10U

void     WeightFilter_Init(void);
void     WeightFilter_Reset(void);
int32_t  WeightFilter_Push(int32_t sample);
int32_t  WeightFilter_Get(void);
int32_t  WeightFilter_GetSpread(void);
uint8_t  WeightFilter_GetCount(void);
void     WeightFilter_Seed(int32_t value);

#endif /* WEIGHT_FILTER_H */
