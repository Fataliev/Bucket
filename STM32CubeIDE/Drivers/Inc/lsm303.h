#ifndef LSM303_H
#define LSM303_H

#include <stdint.h>

/* LSM303DLHC: акселерометр (I2C 0x19) и магнетометр (I2C 0x1E).
   Магнетометр в ТЗ не используется, команда COMPASS — диагностическая. */
typedef struct {
    int16_t  ax_mg;
    int16_t  ay_mg;
    int16_t  az_mg;
    int32_t  tilt_mdeg;    /* угол от вертикали, тысячные градуса */
    uint8_t  tilt_flag;    /* 1 = наклон больше допустимого (2 град.) */
    uint8_t  valid;        /* 1 = данные актуальны */
    uint8_t  who_am_i;     /* диагностика: WHO_AM_I_A (на DLHC нет) */
    uint8_t  dbg_step;     /* диагностика: шаг ошибки I2C (0 = OK) */
    uint16_t dbg_sr1;      /* диагностика: SR1 в момент ошибки */
    uint8_t  dbg_ctrl1;    /* диагностика: прочитанный CTRL1_A */
    uint8_t  dbg_ctrl4;    /* диагностика: прочитанный CTRL4_A */
} AccelData_t;

typedef struct {
    int16_t  x;            /* сырые коды: X, Y, Z */
    int16_t  y;
    int16_t  z;
    uint8_t  id[3];        /* IRA/IRB/IRC (ожидается 48 34 33) */
    uint8_t  ok;           /* 1 = чтение данных успешно */
    uint8_t  dbg_step;     /* диагностика: шаг ошибки I2C */
} MagData_t;

void              Accel_Init(void);
uint8_t           Accel_Read(void);          /* опрос датчика, обновляет данные/флаг */
void              Accel_Task(void);          /* фоновая задача 1 Гц */
const AccelData_t *Accel_Get(void);
uint8_t           Accel_GetTiltFlag(void);

uint8_t           Mag_Read(void);            /* опрос магнетометра */
const MagData_t  *Mag_Get(void);

#endif /* LSM303_H */
