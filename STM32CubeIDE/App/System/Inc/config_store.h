#ifndef CONFIG_STORE_H
#define CONFIG_STORE_H

#include <stdint.h>

/* Конфигурация прибора, хранимая в M24C64 (I2C1, 7-бит адрес 0x50).
   По ТЗ Приложение Е: заголовок 0x0000..0x000F (Magic 0xB0C4, версия, CRC16),
   конфигурация 0x00D0..0x00FF. Здесь храним только конфигурацию и её CRC. */

typedef struct {
    char     addr;            /* адрес SDI-12 (по умолчанию '0') */
    uint8_t  line;            /* aOCL: 0=SDI-12, 1=RS-485 2W, 2=RS-485 4W */
    uint8_t  proto;           /* aOCM: 0=SDI-12, 1=ASCII */
    uint8_t  baud;            /* aOCR: 0..6 (1200..115200) */
    uint8_t  temp_unit;       /* aOUT: 0=°C, 1=°F */
    uint8_t  int_unit;        /* aOUI: 0=мм/мин, 1=мм/ч, 2=дюйм/мин, 3=дюйм/ч */
    uint8_t  pulse_freq;      /* aOCI: 0=5 Гц, 1=2 Гц */
    uint8_t  pulse_coeff;     /* aOSI: 0=0.05, 1=0.1, 2=0.2 мм */
    uint8_t  heater_mode;     /* aOCH: 0 выкл, 1..4 режимы */
    int16_t  temp_target;     /* aOCHS: +2..+9 °C */
    int16_t  temp_min;        /* aOCHG: -40..+9 °C */
    uint16_t after_run_min;   /* aOCHD: 1..1440 мин */
    uint8_t  nws_h;           /* aOCHZ: часы 0..23 */
    uint8_t  nws_m;           /*        минуты 0..59 */
    uint8_t  nws_s;           /*        секунды 0..59 */
    uint16_t self_test_min;   /* aOCHT: 1..10080 мин */
} AppConfig_t;

/* Калибровки и ID датчиков (расширение карты EEPROM, блок 0x0100+).
   Блок 0x0100: magic 0xCA11, версия 1, CRC16, payload 52 байта. */
typedef struct {
    uint8_t  valid;            /* 1 = блок 0x0100 прочитан, CRC верна */
    int32_t  tare_g;           /* тара, целые граммы */
    uint32_t d22_off, d22_fs;
    uint32_t d23_off, d23_fs;
    uint32_t b6_off,  b6_fs;
    uint32_t b7_off,  b7_fs;
    uint32_t b8_off,  b8_fs;
    uint32_t b6_alpha_milli;   /* 1000 = номинал */
    uint32_t b7_alpha_milli;
    uint8_t  ds18b20_id[3][8]; /* 0x0050..0x00AF (3 x 8 байт) */
    uint8_t  ds18b20_id_valid[3];
} ConfigCalib_t;

/* Заполнить структуру заводскими значениями. */
void Config_Defaults(AppConfig_t *cfg);

/* Загрузить конфигурацию из EEPROM; при ошибке/пустой EEPROM — defaults. */
void Config_Load(void);

/* Доступ к калибровкам (блок 0x0100 и ID DS18B20). */
const ConfigCalib_t *Config_GetCalib(void);
uint8_t Config_SaveCalib(void);
extern volatile uint8_t g_cfg_dbg_irq;   /* временно: шаг ошибки записи EEPROM */

/* Запомнить тару (граммы) и сохранить блок калибровок в EEPROM. */
uint8_t Config_SetTare(int32_t tare_g);
uint8_t Config_I2cProbe(uint8_t addr7);   /* временно: диагностика шины */

/* Указатели на текущую конфигурацию в RAM. */
const AppConfig_t *Config_Get(void);
AppConfig_t       *Config_GetMutable(void);

/* Записать конфигурацию и заголовок с CRC в EEPROM.
   Возвращает 1 при успехе, 0 при ошибке I2C. */
uint8_t Config_Save(void);

#endif /* CONFIG_STORE_H */
