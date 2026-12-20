#ifndef RTD_TEMP_H
#define RTD_TEMP_H

#include <stdint.h>
#include "measure_fsm.h"

/* Источник T_LC (ТЗ: DS18B20 -> B8 -> B6; NO = все недостоверны). */
#define TEMP_SRC_DS18B20  0U
#define TEMP_SRC_B8       1U
#define TEMP_SRC_B6       2U
#define TEMP_SRC_NO       3U

#define TEMP_TLC_DEFAULT_MILLI  25000L   /* +25.000 C при tsrc=NO */

typedef struct {
    int32_t b6_milli;       /* тысячные C, 0 при invalid */
    int32_t b7_milli;
    int32_t b8_milli;
    int32_t tlc_milli;      /* выбранный T_LC */
    uint8_t b6_valid;
    uint8_t b7_valid;
    uint8_t b8_valid;
    uint8_t tsrc;           /* TEMP_SRC_* */
} RtdTempState_t;

void                   RtdTemp_Init(void);
void                   RtdTemp_Update(const MeasureResult_t *r);
const RtdTempState_t  *RtdTemp_Get(void);

/* Внешний DS18B20 (Stage 4). valid=0 сбрасывает источник. */
void                   Temperature_SetDs18b20(int32_t t_milli, uint8_t valid);

int32_t                Temperature_GetTlcMilli(void);
uint8_t                Temperature_GetSource(void);
const char            *Temperature_GetSourceName(void);

/* Функция для опроса DS18B20 */
uint8_t                RtdTemp_UpdateDs18b20(void);

#endif /* RTD_TEMP_H */
