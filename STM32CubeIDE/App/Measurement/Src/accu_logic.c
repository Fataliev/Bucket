#include "accu_logic.h"
#include <string.h>

/* Окно интенсивности: 10 циклов по 6 с = 60 с, сумма приращений за минуту
   численно равна интенсивности в мм/мин. */
#define ACCU_HIST_LEN 10U

static int32_t s_hist[ACCU_HIST_LEN];
static uint8_t s_hist_idx = 0U;
static int32_t s_rt = 0;
static int32_t s_nrt = 0;
static int32_t s_total = 0;

void Accu_Init(void)
{
    memset(s_hist, 0, sizeof(s_hist));
    s_hist_idx = 0U;
    s_rt = 0;
    s_nrt = 0;
    s_total = 0;
}

void Accu_Update(const WeightState_t *w)
{
    int32_t delta = 0;

    if ((w != NULL) && (w->accepted != 0U) && (w->delta_mm_milli > 0)) {
        delta = w->delta_mm_milli;
    }

    s_hist[s_hist_idx] = delta;
    s_hist_idx = (uint8_t)((s_hist_idx + 1U) % ACCU_HIST_LEN);

    if (delta > 0) {
        s_rt += delta;
        s_nrt += delta;
        s_total += delta;
        if (s_total > ACCU_TOTAL_LIMIT_MILLI) {
            s_total = 0;   /* при превышении 500 мм Accu total NRT сбрасывается */
        }
    }
}

void Accu_Reset(uint8_t total_only)
{
    if (total_only != 0U) {
        s_total = 0;
    } else {
        s_rt = 0;
        s_nrt = 0;
    }
}

int32_t Accu_GetIntensityMilli(void)
{
    int32_t sum = 0;
    uint8_t i;

    for (i = 0U; i < ACCU_HIST_LEN; i++) {
        sum += s_hist[i];
    }
    if (sum < ACCU_INTENSITY_MIN_MILLI) {
        return 0;   /* ниже порога 0.1 мм/мин — вывод 0.00 */
    }
    return sum;
}

int32_t Accu_GetRtMilli(void)    { return s_rt; }
int32_t Accu_GetNrtMilli(void)   { return s_nrt; }
int32_t Accu_GetTotalMilli(void) { return s_total; }
