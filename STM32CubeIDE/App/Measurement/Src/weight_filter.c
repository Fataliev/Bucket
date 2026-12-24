#include "weight_filter.h"
#include <string.h>

static int32_t  s_buf[WEIGHT_FILTER_WINDOW];
static uint8_t  s_idx = 0U;      /* позиция следующей записи (самый старый элемент) */
static uint8_t  s_count = 0U;    /* сколько отсчётов накоплено (0..WEIGHT_FILTER_WINDOW) */
static int64_t  s_sum = 0;

/* Округление среднего до целого грамма (round half away from zero). */
static int32_t WeightFilter_Mean(int64_t sum, uint8_t count)
{
    int64_t half;

    if (count == 0U) { return 0; }
    half = (int64_t)(count / 2U);
    if (sum >= 0) { return (int32_t)((sum + half) / (int64_t)count); }
    return (int32_t)((sum - half) / (int64_t)count);
}

void WeightFilter_Reset(void)
{
    memset(s_buf, 0, sizeof(s_buf));
    s_idx   = 0U;
    s_count = 0U;
    s_sum   = 0;
}

void WeightFilter_Init(void)
{
    WeightFilter_Reset();
}

int32_t WeightFilter_Push(int32_t sample)
{
    if (s_count < WEIGHT_FILTER_WINDOW) {
        s_buf[s_idx] = sample;
        s_sum += (int64_t)sample;
        s_count++;
    } else {
        s_sum -= (int64_t)s_buf[s_idx];
        s_buf[s_idx] = sample;
        s_sum += (int64_t)sample;
    }
    s_idx = (uint8_t)((s_idx + 1U) % WEIGHT_FILTER_WINDOW);
    return WeightFilter_Mean(s_sum, s_count);
}

int32_t WeightFilter_Get(void)
{
    return WeightFilter_Mean(s_sum, s_count);
}

/* Размах (max - min) накопленных отсчётов: 0 при count < 2. */
int32_t WeightFilter_GetSpread(void)
{
    int32_t mn;
    int32_t mx;
    uint8_t i;

    if (s_count < 2U) { return 0; }
    mn = s_buf[0];
    mx = s_buf[0];
    for (i = 1U; i < s_count; i++) {
        if (s_buf[i] < mn) { mn = s_buf[i]; }
        if (s_buf[i] > mx) { mx = s_buf[i]; }
    }
    return mx - mn;
}

uint8_t WeightFilter_GetCount(void)
{
    return s_count;
}

void WeightFilter_Seed(int32_t value)
{
    uint8_t i;

    for (i = 0U; i < WEIGHT_FILTER_WINDOW; i++) {
        s_buf[i] = value;
    }
    s_idx   = 0U;
    s_count = (uint8_t)WEIGHT_FILTER_WINDOW;
    s_sum   = (int64_t)value * (int64_t)WEIGHT_FILTER_WINDOW;
}
