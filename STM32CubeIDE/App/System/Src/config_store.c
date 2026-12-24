#include "config_store.h"
#include "main.h"
#include "i2c.h"
#include "platform_tick.h"
#include "stm32f1xx_ll_i2c.h"
#include <stddef.h>

#define CFG_EEPROM_ADDR      0x50U     /* 7-битный адрес M24C64 */
#define CFG_EEPROM_HEADER    0x0000U   /* magic(2)+ver(1)+crc(2) */
#define CFG_EEPROM_DATA      0x00D0U   /* конфигурация (ТЗ Прил. Е) */

#define CFG_DSID_ADDR        0x0050U   /* ID DS18B20: 3 x 8 байт */
#define CFG_CAL_ADDR         0x0100U   /* расширенный блок калибровок */
#define CFG_CAL_MAGIC        0xCA11U
#define CFG_CAL_VERSION      0x01U
#define CFG_CAL_HDR_LEN      8U
#define CFG_CAL_PAYLOAD_LEN  52U

#define CFG_MAGIC            0xB0C4U
#define CFG_VERSION          0x01U
#define CFG_PAYLOAD_LEN      20U       /* сериализованный размер AppConfig_t */
#define CFG_HEADER_LEN       5U
#define CFG_WRITE_DELAY_MS   10U       /* внутренняя запись M24C64 до 5 мс + запас */

static AppConfig_t   s_cfg;
static ConfigCalib_t s_calib;
static uint8_t       s_loaded = 0U;
static uint8_t       s_calib_loaded = 0U;
volatile uint8_t     g_cfg_dbg_irq = 0U;

static void Config_LoadCalib(void);

/* --- CRC-16/IBM-SDLC (poly 0x1021, init 0xFFFF) для заголовка --- */
static uint16_t Cfg_Crc16(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFFU;
    uint16_t i;
    uint8_t  b;

    for (i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0U; b < 8U; b++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/* --- Низкоуровневый polling-доступ к I2C1 (M24C64) --- */

static uint8_t Cfg_WaitFlag(uint32_t mask, uint32_t timeout_ms)
{
    uint32_t t0 = GetTick();
    while (((I2C1->SR1 & mask) == 0U)) {
        if (LL_I2C_IsActiveFlag_AF(I2C1) != 0U) { return 0U; }
        if ((uint32_t)(GetTick() - t0) >= timeout_ms) { return 0U; }
    }
    return 1U;
}

static void Cfg_Abort(void)
{
    LL_I2C_ClearFlag_AF(I2C1);
    LL_I2C_GenerateStopCondition(I2C1);
    {
        uint32_t t0 = GetTick();
        while (LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) {
            if ((uint32_t)(GetTick() - t0) >= 5U) { break; }
        }
    }
}

/* Восстановление I2C1 при зависании: 9 импульсов SCL (bit-bang) + STOP,
   полный сброс периферии через RCC (APB1RSTR) и реинициализация.
   Нужно, если EEPROM удерживает SDA или BUSY/STOP залипли: PE=0/1
   недостаточно (проверено на стенде — см. Acc_BusRecover в lsm303.c). */
static void Cfg_BusRecover(void)
{
    uint32_t t0;
    uint8_t  i;

    /* PB6=SCL, PB7=SDA: временно GPIO open-drain. */
    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_6, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_7, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_SetPinOutputType(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_7, LL_GPIO_OUTPUT_OPENDRAIN);
    LL_GPIO_SetPinSpeed(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_7, LL_GPIO_SPEED_FREQ_HIGH);
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_7);

    for (i = 0U; i < 9U; i++) {
        LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_6);
        t0 = GetTick();
        while ((uint32_t)(GetTick() - t0) < 1U) { }   /* ~50 кГц достат. */
        LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_6);
        t0 = GetTick();
        while ((uint32_t)(GetTick() - t0) < 1U) { }
    }
    /* STOP: SDA 0 -> 1 при SCL = 1. */
    LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_7);
    t0 = GetTick();
    while ((uint32_t)(GetTick() - t0) < 1U) { }
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_7);
    t0 = GetTick();
    while ((uint32_t)(GetTick() - t0) < 1U) { }

    /* Полный сброс периферии через RCC, вернуть AF open-drain и
       переинициализировать I2C1; сбросить остаточные флаги. */
    LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_I2C1);
    LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_I2C1);
    MX_I2C1_Init();
    LL_I2C_ClearFlag_AF(I2C1);
    LL_I2C_ClearFlag_ADDR(I2C1);
    t0 = GetTick();
    while ((uint32_t)(GetTick() - t0) < 2U) { }
}

static uint8_t Cfg_Start(void)
{
    uint32_t t0 = GetTick();
    while (LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) {
        if ((uint32_t)(GetTick() - t0) >= 10U) {
            Cfg_BusRecover();
            t0 = GetTick();
            if (LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) { return 0U; }
            break;
        }
    }
    LL_I2C_GenerateStartCondition(I2C1);
    return Cfg_WaitFlag(I2C_SR1_SB, 5U);
}

static uint8_t Cfg_SendAddr(uint8_t addr8)
{
    LL_I2C_TransmitData8(I2C1, addr8);
    if (Cfg_WaitFlag(I2C_SR1_ADDR, 5U) == 0U) {
        g_cfg_dbg_irq = (LL_I2C_IsActiveFlag_AF(I2C1) != 0U) ? 0x31U : 0x32U;
        Cfg_Abort();
        return 0U;
    }
    LL_I2C_ClearFlag_ADDR(I2C1);
    return 1U;
}

static uint8_t Cfg_WriteByte(uint8_t byte)
{
    if (Cfg_WaitFlag(I2C_SR1_TXE, 5U) == 0U) { Cfg_Abort(); return 0U; }
    LL_I2C_TransmitData8(I2C1, byte);
    return 1U;
}

static uint8_t Cfg_WritePage(uint16_t mem, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    uint32_t t0;

    if (Cfg_Start() == 0U) { g_cfg_dbg_irq = 0x11U; Cfg_Abort(); return 0U; }
    if (Cfg_SendAddr((uint8_t)(CFG_EEPROM_ADDR << 1)) == 0U) { return 0U; }
    if (Cfg_WriteByte((uint8_t)(mem >> 8)) == 0U) { g_cfg_dbg_irq = 0x13U; return 0U; }
    if (Cfg_WriteByte((uint8_t)(mem & 0xFFU)) == 0U) { g_cfg_dbg_irq = 0x14U; return 0U; }
    for (i = 0U; i < len; i++) {
        if (Cfg_WriteByte(buf[i]) == 0U) { g_cfg_dbg_irq = (uint8_t)(0x20U + i); return 0U; }
    }
    if (Cfg_WaitFlag(I2C_SR1_BTF, 5U) == 0U) { g_cfg_dbg_irq = 0x15U; Cfg_Abort(); return 0U; }
    LL_I2C_GenerateStopCondition(I2C1);

    /* Внутренняя запись M24C64 — до 5 мс. */
    t0 = GetTick();
    while ((uint32_t)(GetTick() - t0) < CFG_WRITE_DELAY_MS) { }
    return 1U;
}

/* Запись с разбиением по страницам M24C64 (32 байта): страница не
   переходит на следующий адрес при переполнении. */
static uint8_t Cfg_EEPROM_Write(uint16_t mem, const uint8_t *buf, uint16_t len)
{
    uint16_t off = 0U;

    if (len == 0U) { return 0U; }
    while (off < len) {
        uint16_t page_off = (uint16_t)((mem + off) & 0x1FU);
        uint16_t chunk    = (uint16_t)(32U - page_off);
        if (chunk > (uint16_t)(len - off)) { chunk = (uint16_t)(len - off); }
        if (Cfg_WritePage((uint16_t)(mem + off), &buf[off], chunk) == 0U) { return 0U; }
        off = (uint16_t)(off + chunk);
    }
    return 1U;
}

static uint8_t Cfg_EEPROM_Read(uint16_t mem, uint8_t *buf, uint16_t len)
{
    uint16_t i;

    if ((len == 0U) || (len > 32U)) { return 0U; }

    if (Cfg_Start() == 0U) { Cfg_Abort(); return 0U; }
    if (Cfg_SendAddr((uint8_t)(CFG_EEPROM_ADDR << 1)) == 0U) { return 0U; }
    if (Cfg_WriteByte((uint8_t)(mem >> 8)) == 0U) { return 0U; }
    if (Cfg_WriteByte((uint8_t)(mem & 0xFFU)) == 0U) { return 0U; }
    if (Cfg_WaitFlag(I2C_SR1_BTF, 20U) == 0U) { Cfg_Abort(); return 0U; }

    /* Repeated START + чтение. */
    LL_I2C_GenerateStartCondition(I2C1);
    if (Cfg_WaitFlag(I2C_SR1_SB, 20U) == 0U) { Cfg_Abort(); return 0U; }
    LL_I2C_TransmitData8(I2C1, (uint8_t)((CFG_EEPROM_ADDR << 1) | 0x01U));
    if (Cfg_WaitFlag(I2C_SR1_ADDR, 20U) == 0U) { Cfg_Abort(); return 0U; }

    if (len == 1U) {
        /* На STM32F1 NACK для последнего байта выставляется ДО сброса ADDR. */
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
        LL_I2C_ClearFlag_ADDR(I2C1);
        if (Cfg_WaitFlag(I2C_SR1_RXNE, 20U) == 0U) { Cfg_Abort(); return 0U; }
        LL_I2C_GenerateStopCondition(I2C1);
        buf[0] = LL_I2C_ReceiveData8(I2C1);
        return 1U;
    }

    if (len == 2U) {
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
        LL_I2C_ClearFlag_ADDR(I2C1);
        if (Cfg_WaitFlag(I2C_SR1_BTF, 20U) == 0U) { Cfg_Abort(); return 0U; }
        LL_I2C_GenerateStopCondition(I2C1);
        buf[0] = LL_I2C_ReceiveData8(I2C1);
        buf[1] = LL_I2C_ReceiveData8(I2C1);
        return 1U;
    }

    LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_ACK);
    LL_I2C_ClearFlag_ADDR(I2C1);

    for (i = 0U; i < (uint16_t)(len - 3U); i++) {
        if (Cfg_WaitFlag(I2C_SR1_RXNE, 20U) == 0U) { Cfg_Abort(); return 0U; }
        buf[i] = LL_I2C_ReceiveData8(I2C1);
    }
    if (Cfg_WaitFlag(I2C_SR1_BTF, 20U) == 0U) { Cfg_Abort(); return 0U; }
    LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
    LL_I2C_GenerateStopCondition(I2C1);
    buf[len - 3U] = LL_I2C_ReceiveData8(I2C1);
    buf[len - 2U] = LL_I2C_ReceiveData8(I2C1);
    buf[len - 1U] = LL_I2C_ReceiveData8(I2C1);
    return 1U;
}

/* Чтение произвольного блока частями не более 32 байт (ограничение M24C64). */
static uint8_t Cfg_EEPROM_ReadBuf(uint16_t mem, uint8_t *buf, uint16_t len)
{
    uint16_t off = 0U;

    while (off < len) {
        uint16_t chunk = (uint16_t)(len - off);
        if (chunk > 32U) { chunk = 32U; }
        if (Cfg_EEPROM_Read((uint16_t)(mem + off), &buf[off], chunk) == 0U) {
            return 0U;
        }
        off = (uint16_t)(off + chunk);
    }
    return 1U;
}

static void Cfg_CalibDefaults(ConfigCalib_t *c)
{
    uint8_t i, j;

    c->valid = 0U;
    c->tare_g = 0;
    c->d22_off = 0U; c->d22_fs = 0U;
    c->d23_off = 0U; c->d23_fs = 0U;
    c->b6_off = 0U;  c->b6_fs = 0U;
    c->b7_off = 0U;  c->b7_fs = 0U;
    c->b8_off = 0U;  c->b8_fs = 0U;
    c->b6_alpha_milli = 1000U;
    c->b7_alpha_milli = 1000U;
    for (i = 0U; i < 3U; i++) {
        c->ds18b20_id_valid[i] = 0U;
        for (j = 0U; j < 8U; j++) { c->ds18b20_id[i][j] = 0U; }
    }
}

static void Cfg_CalibSerialize(const ConfigCalib_t *c, uint8_t *p)
{
    uint32_t v32;
    uint32_t vals[12];
    uint8_t  i, j, k = 0U;
    int32_t  tg = c->tare_g;

    p[k++] = (uint8_t)((uint32_t)tg & 0xFFU);
    p[k++] = (uint8_t)(((uint32_t)tg >> 8) & 0xFFU);
    p[k++] = (uint8_t)(((uint32_t)tg >> 16) & 0xFFU);
    p[k++] = (uint8_t)(((uint32_t)tg >> 24) & 0xFFU);

    vals[0] = c->d22_off; vals[1] = c->d22_fs;
    vals[2] = c->d23_off; vals[3] = c->d23_fs;
    vals[4] = c->b6_off;  vals[5] = c->b6_fs;
    vals[6] = c->b7_off;  vals[7] = c->b7_fs;
    vals[8] = c->b8_off;  vals[9] = c->b8_fs;
    vals[10] = c->b6_alpha_milli;
    vals[11] = c->b7_alpha_milli;
    for (i = 0U; i < 12U; i++) {
        v32 = vals[i];
        for (j = 0U; j < 4U; j++) { p[k++] = (uint8_t)(v32 >> (8U * j)); }
    }
}

static void Cfg_CalibDeserialize(const uint8_t *p, ConfigCalib_t *c)
{
    uint32_t vals[12];
    int32_t  tg;
    uint8_t  i, j, k = 0U;

    tg = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
    c->tare_g = tg;
    k = 4U;
    for (i = 0U; i < 12U; i++) {
        vals[i] = 0U;
        for (j = 0U; j < 4U; j++) {
            vals[i] |= ((uint32_t)p[k++] << (8U * j));
        }
    }
    c->d22_off = vals[0]; c->d22_fs = vals[1];
    c->d23_off = vals[2]; c->d23_fs = vals[3];
    c->b6_off  = vals[4]; c->b6_fs  = vals[5];
    c->b7_off  = vals[6]; c->b7_fs  = vals[7];
    c->b8_off  = vals[8]; c->b8_fs  = vals[9];
    c->b6_alpha_milli = vals[10];
    c->b7_alpha_milli = vals[11];
}

static void Config_LoadCalib(void)
{
    uint8_t hdr[CFG_CAL_HDR_LEN];
    uint8_t payload[CFG_CAL_PAYLOAD_LEN];
    uint8_t ids[24];
    uint16_t magic, crc, len;
    uint8_t i, j;

    Cfg_CalibDefaults(&s_calib);
    s_calib_loaded = 1U;

    /* ID DS18B20 по карте ТЗ (0x0050..0x00AF). */
    if (Cfg_EEPROM_ReadBuf(CFG_DSID_ADDR, ids, (uint16_t)sizeof(ids)) != 0U) {
        for (i = 0U; i < 3U; i++) {
            uint8_t nonzero = 0U;
            for (j = 0U; j < 8U; j++) {
                s_calib.ds18b20_id[i][j] = ids[(uint16_t)i * 8U + j];
                if (ids[(uint16_t)i * 8U + j] != 0x00U &&
                    ids[(uint16_t)i * 8U + j] != 0xFFU) {
                    nonzero = 1U;
                }
            }
            /* Семейство DS18B20 = 0x28 (младший байт ROM). */
            if ((nonzero != 0U) && (s_calib.ds18b20_id[i][0] == 0x28U)) {
                s_calib.ds18b20_id_valid[i] = 1U;
            }
        }
    }

    if (Cfg_EEPROM_ReadBuf(CFG_CAL_ADDR, hdr, CFG_CAL_HDR_LEN) == 0U) { return; }
    magic = (uint16_t)((uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8));
    len   = (uint16_t)((uint16_t)hdr[6] | ((uint16_t)hdr[7] << 8));
    crc   = (uint16_t)((uint16_t)hdr[4] | ((uint16_t)hdr[5] << 8));
    if ((magic != CFG_CAL_MAGIC) || (hdr[2] != CFG_CAL_VERSION) ||
        (len != CFG_CAL_PAYLOAD_LEN)) {
        return;
    }
    if (Cfg_EEPROM_ReadBuf((uint16_t)(CFG_CAL_ADDR + CFG_CAL_HDR_LEN), payload,
                           CFG_CAL_PAYLOAD_LEN) == 0U) {
        return;
    }
    if (crc != Cfg_Crc16(payload, CFG_CAL_PAYLOAD_LEN)) { return; }

    Cfg_CalibDeserialize(payload, &s_calib);
    if ((s_calib.b6_alpha_milli < 900U) || (s_calib.b6_alpha_milli > 1100U) ||
        (s_calib.b7_alpha_milli < 900U) || (s_calib.b7_alpha_milli > 1100U)) {
        s_calib.b6_alpha_milli = 1000U;
        s_calib.b7_alpha_milli = 1000U;
    }
    s_calib.valid = 1U;
}

/* --- Сериализация (явный порядок байт, Little-Endian) --- */

static void Cfg_Serialize(const AppConfig_t *c, uint8_t *p)
{
    uint16_t v;

    p[0]  = (uint8_t)c->addr;
    p[1]  = c->line;
    p[2]  = c->proto;
    p[3]  = c->baud;
    p[4]  = c->temp_unit;
    p[5]  = c->int_unit;
    p[6]  = c->pulse_freq;
    p[7]  = c->pulse_coeff;
    p[8]  = c->heater_mode;

    v = (uint16_t)c->temp_target;
    p[9]  = (uint8_t)(v & 0xFFU);
    p[10] = (uint8_t)(v >> 8);

    v = (uint16_t)c->temp_min;
    p[11] = (uint8_t)(v & 0xFFU);
    p[12] = (uint8_t)(v >> 8);

    p[13] = (uint8_t)(c->after_run_min & 0xFFU);
    p[14] = (uint8_t)(c->after_run_min >> 8);

    p[15] = c->nws_h;
    p[16] = c->nws_m;
    p[17] = c->nws_s;

    p[18] = (uint8_t)(c->self_test_min & 0xFFU);
    p[19] = (uint8_t)(c->self_test_min >> 8);
}

static void Cfg_Deserialize(const uint8_t *p, AppConfig_t *c)
{
    c->addr = (char)p[0];
    c->line = p[1];
    c->proto = p[2];
    c->baud = p[3];
    c->temp_unit = p[4];
    c->int_unit = p[5];
    c->pulse_freq = p[6];
    c->pulse_coeff = p[7];
    c->heater_mode = p[8];

    c->temp_target   = (int16_t)((uint16_t)p[9]  | ((uint16_t)p[10] << 8));
    c->temp_min      = (int16_t)((uint16_t)p[11] | ((uint16_t)p[12] << 8));
    c->after_run_min = (uint16_t)((uint16_t)p[13] | ((uint16_t)p[14] << 8));
    c->nws_h = p[15];
    c->nws_m = p[16];
    c->nws_s = p[17];
    c->self_test_min = (uint16_t)((uint16_t)p[18] | ((uint16_t)p[19] << 8));
}

void Config_Defaults(AppConfig_t *cfg)
{
    cfg->addr          = '0';
    /* ADR-004: по умолчанию RS-485 2 провода, ASCII, 9600 8N1. */
    cfg->line          = 1U;
    cfg->proto         = 1U;
    cfg->baud          = 3U;
    cfg->temp_unit     = 0U;
    cfg->int_unit      = 0U;
    cfg->pulse_freq    = 0U;
    cfg->pulse_coeff   = 1U;
    cfg->heater_mode   = 1U;   /* ТЗ 2.7.1: режим #1 (непрерывный) */
    cfg->temp_target   = 4;    /* ТЗ: +4 °C */
    cfg->temp_min      = -30;  /* руководство Pluvio: -30 °C */
    cfg->after_run_min = 20U;
    cfg->nws_h         = 14U;
    cfg->nws_m         = 0U;
    cfg->nws_s         = 0U;
    cfg->self_test_min = 60U;
}

void Config_Load(void)
{
    uint8_t hdr[CFG_HEADER_LEN];
    uint8_t payload[CFG_PAYLOAD_LEN];
    uint16_t magic;
    uint16_t crc;
    AppConfig_t tmp;

    Config_Defaults(&s_cfg);
    s_loaded = 1U;
    Config_LoadCalib();

    if (Cfg_EEPROM_Read(CFG_EEPROM_HEADER, hdr, CFG_HEADER_LEN) == 0U) { return; }
    magic = (uint16_t)((uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8));
    if ((magic != CFG_MAGIC) || (hdr[2] != CFG_VERSION)) { return; }

    if (Cfg_EEPROM_Read(CFG_EEPROM_DATA, payload, CFG_PAYLOAD_LEN) == 0U) { return; }
    crc = (uint16_t)((uint16_t)hdr[3] | ((uint16_t)hdr[4] << 8));
    if (crc != Cfg_Crc16(payload, CFG_PAYLOAD_LEN)) { return; }

    Cfg_Deserialize(payload, &tmp);
    /* Проверка допустимости полей (защита от мусора/старой раскладки). */
    if ((tmp.line > 2U) || (tmp.proto > 1U) || (tmp.baud > 6U) ||
        (tmp.temp_unit > 1U) || (tmp.int_unit > 3U) ||
        (tmp.pulse_freq > 1U) || (tmp.pulse_coeff > 2U) ||
        (tmp.heater_mode > 4U) || (tmp.temp_target < 2) ||
        (tmp.temp_target > 9) || (tmp.temp_min < -40) ||
        (tmp.temp_min > 9) || (tmp.after_run_min < 1U) ||
        (tmp.after_run_min > 1440U) || (tmp.nws_h > 23U) ||
        (tmp.nws_m > 59U) || (tmp.nws_s > 59U) ||
        (tmp.self_test_min < 1U) || (tmp.self_test_min > 10080U)) {
        return;
    }
    s_cfg = tmp;
}

const AppConfig_t *Config_Get(void)
{
    if (s_loaded == 0U) { Config_Load(); }
    return &s_cfg;
}

AppConfig_t *Config_GetMutable(void)
{
    if (s_loaded == 0U) { Config_Load(); }
    return &s_cfg;
}

uint8_t Config_Save(void)
{
    uint8_t payload[CFG_PAYLOAD_LEN];
    uint8_t hdr[CFG_HEADER_LEN];
    uint16_t crc;

    Cfg_Serialize(&s_cfg, payload);
    crc = Cfg_Crc16(payload, CFG_PAYLOAD_LEN);
    hdr[0] = (uint8_t)(CFG_MAGIC & 0xFFU);
    hdr[1] = (uint8_t)(CFG_MAGIC >> 8);
    hdr[2] = CFG_VERSION;
    hdr[3] = (uint8_t)(crc & 0xFFU);
    hdr[4] = (uint8_t)(crc >> 8);

    /* Сначала данные, затем заголовок: при обрыве питания CRC не сойдётся. */
    if (Cfg_EEPROM_Write(CFG_EEPROM_DATA, payload, CFG_PAYLOAD_LEN) == 0U) { return 0U; }
    if (Cfg_EEPROM_Write(CFG_EEPROM_HEADER, hdr, CFG_HEADER_LEN) == 0U) { return 0U; }
    return 1U;
}

const ConfigCalib_t *Config_GetCalib(void)
{
    if (s_calib_loaded == 0U) { Config_LoadCalib(); }
    return &s_calib;
}

uint8_t Config_SaveCalib(void)
{
    uint8_t  hdr[CFG_CAL_HDR_LEN];
    uint8_t  payload[CFG_CAL_PAYLOAD_LEN];
    uint16_t crc;

    Cfg_CalibSerialize(&s_calib, payload);
    crc = Cfg_Crc16(payload, CFG_CAL_PAYLOAD_LEN);
    hdr[0] = (uint8_t)(CFG_CAL_MAGIC & 0xFFU);
    hdr[1] = (uint8_t)(CFG_CAL_MAGIC >> 8);
    hdr[2] = CFG_CAL_VERSION;
    hdr[3] = 0U;
    hdr[4] = (uint8_t)(crc & 0xFFU);
    hdr[5] = (uint8_t)(crc >> 8);
    hdr[6] = (uint8_t)(CFG_CAL_PAYLOAD_LEN & 0xFFU);
    hdr[7] = (uint8_t)(CFG_CAL_PAYLOAD_LEN >> 8);

    g_cfg_dbg_irq = 0U;
    if (Cfg_EEPROM_Write((uint16_t)(CFG_CAL_ADDR + CFG_CAL_HDR_LEN),
                         payload, CFG_CAL_PAYLOAD_LEN) == 0U) {
        if (g_cfg_dbg_irq == 0U) { g_cfg_dbg_irq = 0x02U; }
        return 0U;
    }
    if (Cfg_EEPROM_Write(CFG_CAL_ADDR, hdr, CFG_CAL_HDR_LEN) == 0U) {
        if (g_cfg_dbg_irq == 0U) { g_cfg_dbg_irq = 0x03U; }
        return 0U;
    }
    g_cfg_dbg_irq = 0U;
    return 1U;
}

uint8_t Config_SetTare(int32_t tare_g)
{
    (void)Config_GetCalib();   /* гарантирует загрузку блока из EEPROM */
    s_calib.tare_g = tare_g;
    s_calib.valid = 1U;
    /* I2C1/EEPROM временно не используется: тара хранится только в ОЗУ,
       в EEPROM не пишем (Config_SaveCalib не вызываем). */
    return 1U;
}

/* Быстрый probe: ACK по 7-битному адресу (диагностика шины I2C). */
uint8_t Config_I2cProbe(uint8_t addr7)
{
    LL_I2C_ClearFlag_AF(I2C1);
    if (Cfg_Start() == 0U) { Cfg_Abort(); return 0U; }
    if (Cfg_SendAddr((uint8_t)(addr7 << 1)) == 0U) { return 0U; }
    LL_I2C_GenerateStopCondition(I2C1);
    {   /* ждём завершения STOP */
        uint32_t t0 = GetTick();
        while (LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) {
            if ((uint32_t)(GetTick() - t0) >= 5U) { break; }
        }
    }
    return 1U;
}
