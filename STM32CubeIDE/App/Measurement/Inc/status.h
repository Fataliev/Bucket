#ifndef STATUS_H
#define STATUS_H

#include <stdint.h>

/* Биты Device Status (таблица 17 ТЗ). */
#define STATUS_DEV_BUCKET_FULL  0x0001U   /* +1    уровень ведра >= 80 % (>=160 мм) */
#define STATUS_DEV_USB          0x0002U   /* +2    USB подключён */
#define STATUS_DEV_POWER_RST    0x0004U   /* +4    перезапуск по сбою питания */
#define STATUS_DEV_SW_RST       0x0008U   /* +8    перезапуск по прошивке */
#define STATUS_DEV_WEIGHT_RANGE 0x0010U   /* +16   изменение веса вне диапазона */
#define STATUS_DEV_SUPPLY_LOW   0x0020U   /* +32   напряжение питания < 7 В */
#define STATUS_DEV_UNSTABLE     0x0040U   /* +64   нестабильное измерение веса */
#define STATUS_DEV_INVALID      0x0080U   /* +128  некорректное измерение веса */
#define STATUS_DEV_BELOW_MIN    0x0100U   /* +256  вес ниже минимума */
#define STATUS_DEV_ABOVE_MAX    0x0200U   /* +512  вес выше максимума */
#define STATUS_DEV_NO_CALIB     0x0400U   /* +1024 нет калибровки веса */

/* Биты Heater Status (таблица 16 ТЗ). */
#define STATUS_HEAT_ORIFICE_HIGH 0x0001U  /* +1    T кромки > 40 °C */
#define STATUS_HEAT_ORIFICE_LOW  0x0002U  /* +2    T кромки < -20 °C */
#define STATUS_HEAT_SENSOR_OPEN  0x0004U  /* +4    датчик не подключён */
#define STATUS_HEAT_SENSOR_SHORT 0x0008U  /* +8    КЗ датчика */
#define STATUS_HEAT_COMM_FAIL    0x0010U  /* +16   нарушен канал обмена с модулем обогрева */
#define STATUS_HEAT_SELFTEST     0x0020U  /* +32   отказ самотестирования */
#define STATUS_HEAT_TEMP_OFF     0x0040U  /* +64   обогрев временно выключен */
#define STATUS_HEAT_OFF          0x0080U  /* +128  обогрев выключен или отсутствует */

#define STATUS_EXT_BLOCK_MS      300000U  /* 5 мин блокировки EXT при подключении USB (ТЗ 2.4.3) */

void     Status_Init(void);
void     Status_SetResetCause(uint32_t rcc_csr);
void     Status_Task(void);           /* 1 Гц: опрос USB/DTR, причина сброса */
uint16_t Status_GetDevice(void);
uint16_t Status_GetHeater(void);
uint8_t  Status_ExtBlocked(void);     /* 1 = SDI-12/RS-485 заблокированы на 5 мин */
void     Status_ClearResetCause(void);/* сбросить +4/+8 после выдачи статуса */

#endif /* STATUS_H */
