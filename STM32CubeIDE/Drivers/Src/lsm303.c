#include "lsm303.h"
#include "main.h"
#include "i2c.h"
#include "platform_tick.h"
#include "stm32f1xx_ll_i2c.h"
#include "stm32f1xx_ll_bus.h"
#include <stddef.h>

/* ============================================================================
   Опыт отладки I2C1 (стенд + логический анализатор), учтённый в драйвере:
   1. Шина I2C1 (PB6/SCL, PB7/SDA) работает на 100 кГц (MX_I2C1_Init:
      CCR=0x00B4, TRISE=0x25, PCLK1=36 МГц). Снижение скорости не помогает:
      на 70 кГц запись CTRL1_A всё равно получает NACK, а на <=60 кГц
      периферия STM32 даёт BERR/BUSY уже на адресе. Рабочий режим — 100 кГц.
   2. Подтяжки R59/R60 = 4.7 кОм к 3.3 В. Измеренные фронты: SCL ~2.07 мкс,
      SDA ~1.94 мкс при норме <=1 мкс; ёмкость шины ~400–500 пФ (норма <=400).
      Для нормы нужны 1.8–2.2 кОм. До замены подтяжек возможны случайные NACK
      и потеря битов, поэтому запись проверяется чтением (read-back), а
      транзакции повторяются.
   3. STOPF не сбрасывать перед следующим START: иначе следующий адрес
      получает NACK (проверено на стенде).
   4. Перед каждым передаваемым байтом ждать TXE, после последнего — BTF,
      и только затем формировать STOP (иначе STOP уходит до байта данных).
   5. В ожидании флага проверять AF раньше ожидаемого флага.
   6. Приём 1 байта: NACK -> clear ADDR -> STOP -> wait RXNE -> read DR.
   7. Не сбрасывать периферию I2C1 (RCC/PeriphReset) в повторах. НО при
      зависании шины (BUSY=1/ошибка BERR, например после неудачного обращения
      к неотвечающему EEPROM 0x50 при старте) MX_I2C1_Init() сам по себе не
      снимает BUSY: нужен сброс I2C1 через RCC (APB1RSTR) + реинициализация
      (проверено на стенде).
   8. Не использовать «прогрев» NACK и правило «пропустить первый NACK,
      верить второму»: сбои случайны, ACK не гарантирует корректность данных.
   ============================================================================ */

#define ACC_I2C_ADDR7_DEF   0x19U   /* LSM303DLHC: акселерометр (адрес фиксирован) */
#define ACC_REG_CTRL1_A     0x20U
#define ACC_REG_CTRL4_A     0x23U
#define ACC_REG_OUT_X_L_A   0x28U

#define ACC_CTRL1_VAL       0x47U   /* 50 Гц, normal, X/Y/Z enable */
#define ACC_CTRL4_VAL       0x88U   /* BDU=1, +-/2g, HR=1 (12 бит) */

/* LSM303DLHC: магнетометр (I2C 0x1E, адрес фиксированный). */
#define MAG_I2C_ADDR7       0x1EU
#define MAG_REG_CRA         0x00U   /* TEMP_EN, DO2..0 */
#define MAG_REG_CRB         0x01U   /* GN2..0 */
#define MAG_REG_MR          0x02U   /* MD1..0 */
#define MAG_REG_OUT_X_H     0x03U   /* далее X_L, Z_H, Z_L, Y_H, Y_L */
#define MAG_REG_SR          0x09U   /* DRDY, LOCK */
#define MAG_REG_IRA         0x0AU   /* 0x48 */
#define MAG_REG_IRB         0x0BU   /* 0x34 */
#define MAG_REG_IRC         0x0CU   /* 0x33 */
#define MAG_CRA_VAL         0x18U   /* TEMP_EN=0, DO=110 (30 Гц) */
#define MAG_CRB_VAL         0x20U   /* GN=001 (+/-1.3 G) */
#define MAG_MR_VAL          0x00U   /* continuous-conversion mode */

#define MAG_ID_IRA          0x48U
#define MAG_ID_IRB          0x34U
#define MAG_ID_IRC          0x33U

#define I2C_TIMEOUT_MS      5U
#define I2C_RETRIES         5U

static AccelData_t s_acc;
static uint8_t     s_addr = ACC_I2C_ADDR7_DEF;
static uint8_t     s_bus_addr = ACC_I2C_ADDR7_DEF; /* 7-битный адрес текущей транзакции */
static MagData_t   s_mag;

/* --- Низкоуровневый I2C1 polling --- */

static uint8_t Acc_WaitFlag(uint32_t mask, uint32_t timeout_ms)
{
    uint32_t t0 = GetTick();
    for (;;) {
        uint32_t sr = I2C1->SR1;
        if ((sr & mask) != 0U) { return 1U; }
        if ((sr & I2C_SR1_AF) != 0U) { return 0U; }
        if ((uint32_t)(GetTick() - t0) >= timeout_ms) { return 0U; }
    }
}

/* STOPF не сбрасываем: LL_I2C_ClearFlag_STOP перед следующим START
   приводит к NACK на следующем адресе (проверено на стенде). */

/* Завершение транзакции: дождаться BUSY=0, без сброса STOPF. */
static void Acc_WaitStop(void)
{
    uint32_t t0 = GetTick();
    while ((LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) &&
           ((uint32_t)(GetTick() - t0) < I2C_TIMEOUT_MS)) { }
    LL_I2C_ClearFlag_AF(I2C1);
}

static void Acc_Stop(void)
{
    LL_I2C_GenerateStopCondition(I2C1);
    Acc_WaitStop();
}

/* Ожидание завершения STOP (BUSY=0). */
static void Acc_WaitBusy(void)
{
    uint32_t t0 = GetTick();
    while ((LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) &&
           ((uint32_t)(GetTick() - t0) < I2C_TIMEOUT_MS)) { }
    Platform_DelayUs(5U);
}

static void Acc_Abort(void)
{
    LL_I2C_ClearFlag_AF(I2C1);
    Acc_Stop();
}

/* Шина свободна? Сбросить остаточные флаги прошлой транзакции. */
static uint8_t Acc_BusFree(void)
{
    uint32_t t0 = GetTick();
    while ((LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) &&
           ((uint32_t)(GetTick() - t0) < I2C_TIMEOUT_MS)) { }
    if (LL_I2C_IsActiveFlag_BUSY(I2C1) != 0U) { return 0U; }
    LL_I2C_ClearFlag_AF(I2C1);
    LL_I2C_ClearFlag_ADDR(I2C1);
    return 1U;
}

/* Аварийное восстановление: 9 импульсов SCL + STOP, сброс периферии I2C1
   через RCC (APB1RSTR) и реинициализация. Нужен при BUSY=1/BERR: одного
   MX_I2C1_Init() (PE=0/1) недостаточно, BUSY/STOP не сбрасываются. */
static void Acc_BusRecover(void)
{
    uint32_t t0;
    uint8_t  i;

    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_6, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_7, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_SetPinOutputType(GPIOB, LL_GPIO_PIN_6, LL_GPIO_OUTPUT_OPENDRAIN);
    LL_GPIO_SetPinOutputType(GPIOB, LL_GPIO_PIN_7, LL_GPIO_OUTPUT_OPENDRAIN);
    LL_GPIO_SetPinSpeed(GPIOB, LL_GPIO_PIN_6, LL_GPIO_SPEED_FREQ_HIGH);
    LL_GPIO_SetPinSpeed(GPIOB, LL_GPIO_PIN_7, LL_GPIO_SPEED_FREQ_HIGH);
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_7);
    Platform_DelayUs(5U);

    for (i = 0U; i < 9U; i++) {
        LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_6);
        Platform_DelayUs(5U);
        LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_6);
        Platform_DelayUs(5U);
    }
    LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_7);
    Platform_DelayUs(5U);
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_6);
    Platform_DelayUs(5U);
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_7);
    Platform_DelayUs(5U);

    LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_I2C1);
    LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_I2C1);
    MX_I2C1_Init();
    LL_I2C_ClearFlag_AF(I2C1);
    LL_I2C_ClearFlag_ADDR(I2C1);
    t0 = GetTick();
    while ((uint32_t)(GetTick() - t0) < 1U) { }
}

static uint8_t Acc_Start(void)
{
    if (Acc_BusFree() == 0U) {
        Acc_BusRecover();
        if (Acc_BusFree() == 0U) { return 0U; }
    }
    LL_I2C_GenerateStartCondition(I2C1);
    if (Acc_WaitFlag(I2C_SR1_SB, I2C_TIMEOUT_MS) == 0U) {
        Acc_Abort();
        return 0U;
    }
    return 1U;
}

static uint8_t Acc_SendAddr(uint8_t addr8)
{
    LL_I2C_TransmitData8(I2C1, addr8);
    if (Acc_WaitFlag(I2C_SR1_ADDR, I2C_TIMEOUT_MS) == 0U) {
        s_acc.dbg_sr1 = (uint16_t)I2C1->SR1;
        Acc_Abort();
        return 0U;
    }
    LL_I2C_ClearFlag_ADDR(I2C1);
    return 1U;
}

static uint8_t Acc_WriteByte(uint8_t b)
{
    if (Acc_WaitFlag(I2C_SR1_TXE, I2C_TIMEOUT_MS) == 0U) { Acc_Abort(); return 0U; }
    LL_I2C_TransmitData8(I2C1, b);
    return 1U;
}

/* Чтение len байт начиная с регистра.
   autoinc=1: старший бит адреса включает авто-инкремент (акселерометр);
   autoinc=0: магнетометр инкрементирует указатель сам, адрес 7-битный. */
static uint8_t Acc_ReadRegsOnce(uint8_t reg, uint8_t *buf, uint8_t len, uint8_t autoinc)
{
    uint8_t i;

    if ((len == 0U) || (len > 8U)) { return 0U; }
    if (Acc_Start() == 0U) { s_acc.dbg_step = 0x01U; return 0U; }
    if (Acc_SendAddr((uint8_t)(s_bus_addr << 1)) == 0U) { s_acc.dbg_step = 0x02U; return 0U; }
    if (Acc_WriteByte((uint8_t)(reg | ((autoinc != 0U) && (len > 1U) ? 0x80U : 0x00U))) == 0U) { s_acc.dbg_step = 0x03U; return 0U; }
    if (Acc_WaitFlag(I2C_SR1_BTF, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x04U; Acc_Abort(); return 0U; }

    LL_I2C_GenerateStartCondition(I2C1);
    if (Acc_WaitFlag(I2C_SR1_SB, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x05U; Acc_Abort(); return 0U; }
    LL_I2C_TransmitData8(I2C1, (uint8_t)((s_bus_addr << 1) | 0x01U));
    if (Acc_WaitFlag(I2C_SR1_ADDR, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x06U; Acc_Abort(); return 0U; }

    if (len == 1U) {
        /* STM32F1, приём 1 байта: ACK=0 -> clear ADDR -> STOP -> wait RXNE -> read DR. */
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
        LL_I2C_ClearFlag_ADDR(I2C1);
        LL_I2C_GenerateStopCondition(I2C1);
        if (Acc_WaitFlag(I2C_SR1_RXNE, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x07U; Acc_Abort(); return 0U; }
        buf[0] = LL_I2C_ReceiveData8(I2C1);
        Acc_WaitBusy();
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_ACK);
        return 1U;
    }
    if (len == 2U) {
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
        LL_I2C_ClearFlag_ADDR(I2C1);
        if (Acc_WaitFlag(I2C_SR1_BTF, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x08U; Acc_Abort(); return 0U; }
        LL_I2C_GenerateStopCondition(I2C1);
        buf[0] = LL_I2C_ReceiveData8(I2C1);
        buf[1] = LL_I2C_ReceiveData8(I2C1);
        Acc_WaitStop();
        LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_ACK);
        return 1U;
    }

    LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_ACK);
    LL_I2C_ClearFlag_ADDR(I2C1);

    for (i = 0U; i < (uint8_t)(len - 2U); i++) {
        if (Acc_WaitFlag(I2C_SR1_RXNE, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x09U; Acc_Abort(); return 0U; }
        buf[i] = LL_I2C_ReceiveData8(I2C1);
    }
    if (Acc_WaitFlag(I2C_SR1_BTF, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x0AU; Acc_Abort(); return 0U; }
    LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_NACK);
    LL_I2C_GenerateStopCondition(I2C1);
    buf[len - 2U] = LL_I2C_ReceiveData8(I2C1);
    buf[len - 1U] = LL_I2C_ReceiveData8(I2C1);
    Acc_WaitStop();
    LL_I2C_AcknowledgeNextData(I2C1, LL_I2C_ACK);
    return 1U;
}

/* Запись одного байта в регистр. */
static uint8_t Acc_WriteRegOnce(uint8_t reg, uint8_t val)
{
    if (Acc_Start() == 0U) { s_acc.dbg_step = 0x11U; return 0U; }
    if (Acc_SendAddr((uint8_t)(s_bus_addr << 1)) == 0U) { s_acc.dbg_step = 0x12U; return 0U; }
    if (Acc_WriteByte(reg) == 0U) { s_acc.dbg_step = 0x13U; return 0U; }
    if (Acc_WriteByte(val) == 0U) { s_acc.dbg_step = 0x14U; return 0U; }
    if (Acc_WaitFlag(I2C_SR1_BTF, I2C_TIMEOUT_MS) == 0U) { s_acc.dbg_step = 0x15U; Acc_Abort(); return 0U; }
    Acc_Stop();
    return 1U;
}

static uint8_t Acc_ReadRegs(uint8_t reg, uint8_t *buf, uint8_t len, uint8_t autoinc)
{
    uint8_t tries;
    for (tries = 0U; tries < I2C_RETRIES; tries++) {
        if (Acc_ReadRegsOnce(reg, buf, len, autoinc) != 0U) { return 1U; }
    }
    return 0U;
}

/* Запись регистра с проверкой чтением (read-back).
   Из-за медленных фронтов на шине (4.7 кОм) возможны случайные NACK и потеря
   битов: успешный ACK не гарантирует, что записалось нужное значение. */
static uint8_t Acc_WriteReg(uint8_t reg, uint8_t val)
{
    uint8_t tries;
    for (tries = 0U; tries < I2C_RETRIES; tries++) {
        uint8_t rb = 0U;
        if (Acc_WriteRegOnce(reg, val) == 0U) { continue; }
        Platform_DelayUs(200U);   /* дать датчику обновить регистр после STOP */
        if (Acc_ReadRegsOnce(reg, &rb, 1U, 0U) == 0U) { continue; }
        if (rb == val) { return 1U; }
        s_acc.dbg_step = 0x16U;   /* read-back не совпал */
    }
    return 0U;
}

/* --- Вычисления --- */

static uint32_t Acc_Isqrt32(uint32_t v)
{
    uint32_t r = 0U;
    uint32_t bit = 1UL << 30;
    while (bit > v) { bit >>= 2; }
    while (bit != 0U) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

/* atan(h/az) в миллиградусах. h >= 0, az > 0 (угол от вертикали, 0..90°). */
static int32_t Acc_AtanMdeg(uint32_t h, uint32_t az)
{
    uint32_t x;
    uint8_t  inv = 0U;
    uint64_t t_e4, a, b, c, corr;
    int64_t  rad_e4;
    int32_t  mdeg;

    if (az == 0U) { return 90000L; }
    if (h > az) {
        inv = 1U;
        if (h == 0U) { return 0L; }
        x = (uint32_t)(((uint64_t)az * 10000ULL) / (uint64_t)h);
    } else {
        x = (uint32_t)(((uint64_t)h * 10000ULL) / (uint64_t)az);
    }
    /* atan(t) = t*(pi/4) - t*(1-t)*(0.2447 + 0.0663*t), t = x/10000. */
    t_e4 = (uint64_t)x;
    a = (t_e4 * 7854ULL) / 10000ULL;
    b = (t_e4 * (10000ULL - t_e4)) / 10000ULL;
    c = 2447ULL + (663ULL * t_e4) / 10000ULL;
    corr = (b * c) / 10000ULL;
    rad_e4 = (int64_t)a - (int64_t)corr;
    if (rad_e4 < 0LL) { rad_e4 = -rad_e4; }
    mdeg = (int32_t)((uint64_t)rad_e4 * 57296ULL / 10000ULL);
    if (inv != 0U) { mdeg = 90000L - mdeg; }
    if (mdeg < 0) { mdeg = 0; }
    if (mdeg > 90000L) { mdeg = 90000L; }
    return mdeg;
}

/* --- Публичный API --- */

void Accel_Init(void)
{
    s_acc.ax_mg = 0;
    s_acc.ay_mg = 0;
    s_acc.az_mg = 0;
    s_acc.tilt_mdeg = 0;
    s_acc.tilt_flag = 0U;
    s_acc.valid = 0U;
    s_acc.who_am_i = 0U;
    s_acc.dbg_step = 0U;
    s_acc.dbg_sr1 = 0U;
    s_acc.dbg_ctrl1 = 0U;
    s_acc.dbg_ctrl4 = 0U;

    /* Адрес акселерометра в DLHC фиксирован (0x19). */
    s_addr = ACC_I2C_ADDR7_DEF;
    s_bus_addr = s_addr;
    (void)Acc_WriteReg(ACC_REG_CTRL1_A, ACC_CTRL1_VAL);
    (void)Acc_WriteReg(ACC_REG_CTRL4_A, ACC_CTRL4_VAL);
}

uint8_t Accel_Read(void)
{
    uint8_t buf[6];
    int16_t raw_x, raw_y, raw_z;
    int32_t ax, ay, az;
    uint32_t h2, az2;
    uint32_t h;

    s_acc.dbg_step = 0U;
    s_acc.dbg_sr1 = 0U;
    s_bus_addr = s_addr;

    /* Проверить, что датчик сконфигурирован: из-за медленных фронтов
       запись CTRL1_A/CTRL4_A при инициализации могла не пройти. */
    {
        uint8_t c1 = 0U;
        uint8_t c4 = 0U;

        if (Acc_ReadRegs(ACC_REG_CTRL1_A, &c1, 1U, 0U) == 0U) {
            s_acc.valid = 0U;
            s_acc.tilt_flag = 0U;
            s_acc.tilt_mdeg = 0;
            return 0U;
        }
        if (Acc_ReadRegs(ACC_REG_CTRL4_A, &c4, 1U, 0U) == 0U) {
            s_acc.valid = 0U;
            s_acc.tilt_flag = 0U;
            s_acc.tilt_mdeg = 0;
            return 0U;
        }
        if ((c1 != ACC_CTRL1_VAL) || (c4 != ACC_CTRL4_VAL)) {
            (void)Acc_WriteReg(ACC_REG_CTRL1_A, ACC_CTRL1_VAL);
            (void)Acc_WriteReg(ACC_REG_CTRL4_A, ACC_CTRL4_VAL);
            if ((Acc_ReadRegs(ACC_REG_CTRL1_A, &c1, 1U, 0U) == 0U) ||
                (Acc_ReadRegs(ACC_REG_CTRL4_A, &c4, 1U, 0U) == 0U)) {
                s_acc.valid = 0U;
                s_acc.tilt_flag = 0U;
                s_acc.tilt_mdeg = 0;
                return 0U;
            }
            if ((c1 != ACC_CTRL1_VAL) || (c4 != ACC_CTRL4_VAL)) {
                s_acc.dbg_ctrl1 = c1;
                s_acc.dbg_ctrl4 = c4;
                s_acc.dbg_step = 0x17U;   /* конфигурация не записалась */
                s_acc.valid = 0U;
                s_acc.tilt_flag = 0U;
                s_acc.tilt_mdeg = 0;
                return 0U;
            }
        }
        s_acc.dbg_ctrl1 = c1;
        s_acc.dbg_ctrl4 = c4;
    }

    if (Acc_ReadRegs(ACC_REG_OUT_X_L_A, buf, 6U, 1U) == 0U) {
        s_acc.valid = 0U;
        s_acc.tilt_flag = 0U;
        s_acc.tilt_mdeg = 0;
        return 0U;
    }
    raw_x = (int16_t)(((uint16_t)buf[1] << 8) | buf[0]);
    raw_y = (int16_t)(((uint16_t)buf[3] << 8) | buf[2]);
    raw_z = (int16_t)(((uint16_t)buf[5] << 8) | buf[4]);
    ax = (int32_t)(raw_x >> 4);
    ay = (int32_t)(raw_y >> 4);
    az = (int32_t)(raw_z >> 4);

    s_acc.ax_mg = (int16_t)ax;
    s_acc.ay_mg = (int16_t)ay;
    s_acc.az_mg = (int16_t)az;

    h2  = (uint32_t)(ax * ax + ay * ay);
    az2 = (uint32_t)(az * az);
    h   = Acc_Isqrt32(h2);

    /* Угол от вертикали; если Z <= 0 (плата вверх дном) — 90 град. */
    if (az > 0) {
        s_acc.tilt_mdeg = Acc_AtanMdeg(h, (uint32_t)az);
        s_acc.tilt_flag = ((uint64_t)h2 * 1000000ULL >
                           (uint64_t)az2 * 1220ULL) ? 1U : 0U;
    } else {
        s_acc.tilt_mdeg = 90000L;
        s_acc.tilt_flag = 1U;
    }
    s_acc.valid = 1U;
    return 1U;
}

void Accel_Task(void)
{
    (void)Accel_Read();
}

const AccelData_t *Accel_Get(void)
{
    return &s_acc;
}

uint8_t Accel_GetTiltFlag(void)
{
    return s_acc.tilt_flag;
}

/* --- Магнетометр LSM303DLHC (I2C 0x1E) ---
   Читаем ID (IRA/IRB/IRC = 48 34 33), переводим в continuous (MR=0x00),
   ждём DRDY и читаем 6 байт данных X/Z/Y. */
uint8_t Mag_Read(void)
{
    uint8_t  buf[6];
    uint8_t  id[3];
    uint8_t  sr = 0U;
    uint8_t  tries;

    s_mag.ok = 0U;
    s_mag.dbg_step = 0U;
    s_bus_addr = MAG_I2C_ADDR7;

    if (Acc_ReadRegs(MAG_REG_IRA, id, 3U, 0U) != 0U) {
        s_mag.id[0] = id[0];
        s_mag.id[1] = id[1];
        s_mag.id[2] = id[2];
    } else {
        s_mag.dbg_step = 0x21U;
        s_bus_addr = s_addr;
        return 0U;
    }
    /* Проверка целостности чтения по ID: при потере битов ID не совпадёт. */
    if ((id[0] != MAG_ID_IRA) || (id[1] != MAG_ID_IRB) || (id[2] != MAG_ID_IRC)) {
        s_mag.dbg_step = 0x23U;
        s_bus_addr = s_addr;
        return 0U;
    }

    if (Acc_WriteReg(MAG_REG_CRA, MAG_CRA_VAL) == 0U) {
        s_mag.dbg_step = 0x24U;
        s_bus_addr = s_addr;
        return 0U;
    }
    if (Acc_WriteReg(MAG_REG_CRB, MAG_CRB_VAL) == 0U) {
        s_mag.dbg_step = 0x25U;
        s_bus_addr = s_addr;
        return 0U;
    }
    if (Acc_WriteReg(MAG_REG_MR, MAG_MR_VAL) == 0U) {
        s_mag.dbg_step = 0x22U;
        s_bus_addr = s_addr;
        return 0U;
    }

    /* Ожидание DRDY в SR_REG_M (бит 0), до ~100 мс. */
    for (tries = 0U; tries < 100U; tries++) {
        if (Acc_ReadRegs(MAG_REG_SR, &sr, 1U, 0U) != 0U) {
            if ((sr & 0x01U) != 0U) { break; }
        }
        Platform_DelayUs(1000U);
    }

    if (Acc_ReadRegs(MAG_REG_OUT_X_H, buf, 6U, 0U) == 0U) {
        s_mag.dbg_step = s_acc.dbg_step;
        s_bus_addr = s_addr;
        return 0U;
    }
    s_bus_addr = s_addr;

    s_mag.x = (int16_t)(((uint16_t)buf[0] << 8) | buf[1]);
    s_mag.z = (int16_t)(((uint16_t)buf[2] << 8) | buf[3]);
    s_mag.y = (int16_t)(((uint16_t)buf[4] << 8) | buf[5]);
    s_mag.ok = 1U;
    return 1U;
}

const MagData_t *Mag_Get(void)
{
    return &s_mag;
}
