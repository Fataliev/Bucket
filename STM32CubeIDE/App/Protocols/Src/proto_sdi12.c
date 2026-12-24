#include "proto_sdi12.h"
#include "proto_ascii.h"
#include "proto_iface.h"
#include "proto_parser.h"
#include "config_store.h"
#include "status.h"
#include <stdio.h>
#include <string.h>

/* --- Идентификация прибора (aI!) ---
   allccccccccmmmmmmvvvxxxxxx<CR><LF>
   a=адрес, ll=длина ID (13), cccccccc=код изготовителя (OTTHACHP),
   mmmmmm=код датчика (LUV2L1), vvv=версия (100), xxxxxx=серийный номер.
   Пример руководства (стр. 43): 013OTTHACHPLUV2L100xxxxxx. */
#define SDI12_ID_VENDOR   "OTTHACHP"
#define SDI12_ID_MODEL    "LUV2L1"
#define SDI12_ID_VER      "100"
#define SDI12_ID_SERIAL   "000000"
#define SDI12_ID_LEN      "13"

#define SDI12_CRC_SEP      ' '

/* Ответ с CRLF одной посылкой (стабильный буфер под DMA EXT). */
static char s_tx[128];

/* Последняя команда M/C/CC: 0 = без CRC, 1 = MC/CC (CRC в D-ответах). */
static uint8_t  s_crc_mode = 0U;

static void Sdi_Send(Proto_Port_t port, const char *s)
{
    uint16_t n = (uint16_t)strlen(s);
    if ((uint16_t)(n + 2U) >= (uint16_t)sizeof(s_tx)) {
        n = (uint16_t)(sizeof(s_tx) - 3U);
    }
    memcpy(s_tx, s, n);
    s_tx[n]      = '\r';
    s_tx[n + 1U] = '\n';
    s_tx[n + 2U] = '\0';
    Proto_SendBuf(port, (const uint8_t *)s_tx, (uint16_t)(n + 2U));
}

static uint8_t Sdi_CmdIs(const char *p, const char *cmd)
{
    while (*cmd != '\0') {
        if (*p != *cmd) { return 0U; }
        p++;
        cmd++;
    }
    return (*p == '\0') ? 1U : 0U;
}

/* Разбор целого без знака из строки фиксированной длины. */
static uint8_t Sdi_ReadInt(const char *p, uint8_t digits, int32_t *out)
{
    int32_t v = 0;
    uint8_t i;
    for (i = 0U; i < digits; i++) {
        if ((p[i] < '0') || (p[i] > '9')) { return 0U; }
        v = v * 10 + (int32_t)(p[i] - '0');
    }
    *out = v;
    return 1U;
}

/* --- Форматирование полей --- */

/* Число со знаком и фиксированной шириной целой части:
   pbb.d / pbbb.d / pbb.dd / pbbb.dd / pbbbb.dd / pbbb.ddd / pbb.ddd / pbb.eee.
   width — число знаков ДО запятой (без знака), dec — после запятой.
   Округление round half up. */
static void Sdi_FmtFixed(char *dst, uint32_t size, int32_t milli,
                         uint8_t width, uint8_t dec)
{
    char     tmp[24];
    char     sign = (milli < 0) ? '-' : '+';
    uint32_t mag = (milli < 0) ? (uint32_t)(-milli) : (uint32_t)milli;
    uint32_t ip = mag / 1000U;
    uint32_t fp = mag % 1000U;
    uint32_t scale = (dec == 1U) ? 10U : ((dec == 2U) ? 100U : 1000U);
    char     ip_str[16];
    uint32_t int_len;
    uint32_t need;
    uint32_t len;
    uint32_t pos = 0U;
    uint32_t i;

    if (dec == 1U) {
        fp = (fp + 50U) / 100U;
    } else if (dec == 2U) {
        fp = (fp + 5U) / 10U;
    }
    if (fp >= scale) {
        fp = 0U;
        ip++;
    }
    (void)snprintf(ip_str, sizeof(ip_str), "%lu", (unsigned long)ip);
    int_len = (uint32_t)strlen(ip_str);

    if (dec == 1U) {
        (void)snprintf(tmp, sizeof(tmp), ".%01lu", (unsigned long)fp);
    } else if (dec == 2U) {
        (void)snprintf(tmp, sizeof(tmp), ".%02lu", (unsigned long)fp);
    } else {
        (void)snprintf(tmp, sizeof(tmp), ".%03lu", (unsigned long)fp);
    }
    len = (uint32_t)strlen(tmp);
    need = (width > int_len) ? (uint32_t)(width - int_len) : 0U;

    if (size < (uint32_t)(1U + need + int_len + len + 1U)) { return; }
    dst[pos++] = sign;
    for (i = 0U; i < need; i++) { dst[pos++] = '0'; }
    memcpy(&dst[pos], ip_str, int_len);
    pos += int_len;
    memcpy(&dst[pos], tmp, len);
    pos += len;
    dst[pos] = '\0';
}

/* Целое со знаком: pbbb (width=3) / pbbbb (width=4), с ведущими нулями. */
static void Sdi_FmtSigned(char *dst, uint32_t size, int32_t v, uint8_t width)
{
    char     tmp[16];
    char     sign = (v < 0) ? '-' : '+';
    uint32_t mag = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
    uint32_t len;
    uint32_t need;
    uint32_t pos = 0U;
    uint32_t i;

    (void)snprintf(tmp, sizeof(tmp), "%lu", (unsigned long)mag);
    len = (uint32_t)strlen(tmp);
    need = (width > len) ? (uint32_t)(width - len) : 0U;
    if (size < (uint32_t)(1U + need + len + 1U)) { return; }
    dst[pos++] = sign;
    for (i = 0U; i < need; i++) { dst[pos++] = '0'; }
    memcpy(&dst[pos], tmp, len);
    pos += len;
    dst[pos] = '\0';
}

/* --- Форматирование значений по единицам aOUI/aOUT --- */

/* Единицы интенсивности: 0=мм/мин, 1=мм/ч, 2=дюйм/мин, 3=дюйм/ч.
   Вход: milli в мм/мин, 1 дюйм = 25.4 мм. */
static void Sdi_FmtIntensity(char *dst, uint32_t size, int32_t mm_min_m,
                             uint8_t unit)
{
    if (unit == 0U) {
        /* мм/мин: pbb.dd (0.00 ... 50.00) */
        Sdi_FmtFixed(dst, size, mm_min_m, 2U, 2U);
    } else if (unit == 1U) {
        /* мм/ч: pbbbb.dd (0.00 ... 3000.00) */
        Sdi_FmtFixed(dst, size, mm_min_m * 60, 4U, 2U);
    } else if (unit == 2U) {
        /* дюйм/мин: pb.ddd (0.000 ... 1.969) */
        Sdi_FmtFixed(dst, size, (mm_min_m * 1000 + 12700) / 25400, 1U, 3U);
    } else {
        /* дюйм/ч: pbbb.ddd (0.000 ... 118.110) */
        Sdi_FmtFixed(dst, size, (mm_min_m * 60 * 1000 + 12700) / 25400, 3U, 3U);
    }
}

/* Единицы накоплений: мм (unit 0/1) или дюймы (unit 2/3).
   is_bucket: 0 = Accu (pbbb.dd / pbb.ddd), 1 = Bucket 200 мм (pbbbb.ee / pbb.eee). */
static void Sdi_FmtAccu(char *dst, uint32_t size, int32_t mm_m,
                        uint8_t unit, uint8_t is_bucket)
{
    if (unit < 2U) {
        if (is_bucket != 0U) {
            /* Ведро 200 мм: pbbbb.ee (7.00 ... 1800.00). */
            Sdi_FmtFixed(dst, size, mm_m, 4U, 2U);
        } else {
            /* Accu: pbbb.dd (0.00 ... 500.00). */
            Sdi_FmtFixed(dst, size, mm_m, 3U, 2U);
        }
    } else {
        int32_t inch_m = (int32_t)(((uint64_t)mm_m * 1000ULL + 12700ULL) / 25400ULL);   /* мм -> тысячные дюйма */
        if (is_bucket != 0U) {
            /* Ведро 200 дюйм: pbb.eee (0.276 ... 70.866). */
            Sdi_FmtFixed(dst, size, inch_m, 2U, 3U);
        } else {
            /* Accu дюйм: pbb.ddd (0.000 ... 19.685). */
            Sdi_FmtFixed(dst, size, inch_m, 2U, 3U);
        }
    }
}

static void Sdi_FmtTemp(char *dst, uint32_t size, int32_t c_m, uint8_t unit)
{
    if (unit == 0U) {
        /* °C: pbb.d (-50.0 ... +70.0) */
        Sdi_FmtFixed(dst, size, c_m, 2U, 1U);
    } else {
        /* °F: pbbb.d (-58.0 ... +158.0): c*9/5+32 */
        int32_t f_m = (c_m * 9) / 5 + 32000;
        Sdi_FmtFixed(dst, size, f_m, 3U, 1U);
    }
}

/* --- Статусы --- */

/* Статусы берутся из актуальных данных прибора; хранение копилки не нужно:
   биты формируются в status.c по текущей причине и сбрасываются при её
   устранении (ТЗ 2.10.1). */

/* --- Ответы на команды --- */

static void Sdi_AnswerId(Proto_Port_t port)
{
    char buf[64];
    (void)snprintf(buf, sizeof(buf), "%c%s%s%s%s%s",
                   Proto_GetAddress(), SDI12_ID_LEN,
                   SDI12_ID_VENDOR, SDI12_ID_MODEL,
                   SDI12_ID_VER, SDI12_ID_SERIAL);
    Sdi_Send(port, buf);
}

/* count — число значений (9/3); two_digits — формат nn двузначный (aC!/aCC!). */
static void Sdi_AnswerMeasure(Proto_Port_t port, uint8_t count,
                              uint8_t crc, uint8_t two_digits)
{
    char buf[16];
    s_crc_mode = crc;
    /* aM!/aMC!/aC!/aCC! сбрасывают Accu RT/NRT и Accu NRT (не total) (таблица 15 ТЗ). */
    Proto_Ascii_AccuReset(0U);
    if (two_digits != 0U) {
        (void)snprintf(buf, sizeof(buf), "%c000%02u", Proto_GetAddress(),
                       (unsigned)count);
    } else {
        (void)snprintf(buf, sizeof(buf), "%c000%u", Proto_GetAddress(),
                       (unsigned)count);
    }
    Sdi_Send(port, buf);
}

/* aD0!/aD1!/aD2!/aD01! — отправить данные. */
static void Sdi_AnswerData(Proto_Port_t port, uint8_t group)
{
    Proto_Ascii_Data_t d;
    const AppConfig_t *cfg = Config_Get();
    char     buf[96];
    uint16_t pos = 0U;
    uint8_t  i;
    uint8_t  count;
    char     vals[4][24];

    Proto_Ascii_GetData(&d);

    if (group == 0U) {
        /* aD0!: Intensity RT, Accu RT/NRT, Accu NRT. */
        Sdi_FmtIntensity(vals[0], sizeof(vals[0]), d.intensity_m, cfg->int_unit);
        Sdi_FmtAccu(vals[1], sizeof(vals[1]), d.accu_rt_m, cfg->int_unit, 0U);
        Sdi_FmtAccu(vals[2], sizeof(vals[2]), d.accu_nrt_m, cfg->int_unit, 0U);
        count = 3U;
    } else if (group == 1U) {
        /* aD1!: Accu total NRT, Bucket RT, Bucket NRT. */
        Sdi_FmtAccu(vals[0], sizeof(vals[0]), d.accu_total_m, cfg->int_unit, 0U);
        Sdi_FmtAccu(vals[1], sizeof(vals[1]), d.bucket_rt_m, cfg->int_unit, 1U);
        Sdi_FmtAccu(vals[2], sizeof(vals[2]), d.bucket_nrt_m, cfg->int_unit, 1U);
        count = 3U;
    } else if (group == 2U) {
        /* aD2!: Temperature load cell, Heater status, Device status. */
        Sdi_FmtTemp(vals[0], sizeof(vals[0]), d.temp_load_m, cfg->temp_unit);
        Sdi_FmtSigned(vals[1], sizeof(vals[1]), d.heater_status, 3U);
        Sdi_FmtSigned(vals[2], sizeof(vals[2]), d.device_status, 4U);
        Status_ClearResetCause();   /* +4/+8 выданы в этом ответе */
        count = 3U;
    } else {
        /* aD01!: Temperature electronics, Supply voltage, Temperature orifice rim. */
        Sdi_FmtTemp(vals[0], sizeof(vals[0]), d.temp_electronics_m, cfg->temp_unit);
        /* Напряжение питания: pbb.d (+4.5 ... +28.0). */
        Sdi_FmtFixed(vals[1], sizeof(vals[1]), d.supply_voltage_m, 2U, 1U);
        Sdi_FmtTemp(vals[2], sizeof(vals[2]), d.temp_orifice_m, cfg->temp_unit);
        count = 3U;
    }

    if (pos < (uint16_t)sizeof(buf)) { buf[pos++] = Proto_GetAddress(); }
    for (i = 0U; i < count; i++) {
        uint16_t n = (uint16_t)strlen(vals[i]);
        if ((i > 0U) && (s_crc_mode != 0U)) {
            /* CRC-режим: разделитель пробел (a<v1 Xv2 Xv3 XCRCX). */
            if (pos < (uint16_t)sizeof(buf)) { buf[pos++] = SDI12_CRC_SEP; }
        }
        if ((uint16_t)(pos + n + 8U) >= (uint16_t)sizeof(buf)) { break; }
        memcpy(&buf[pos], vals[i], n);
        pos = (uint16_t)(pos + n);
    }

    if (s_crc_mode != 0U) {
        uint16_t crc = Proto_Ascii_Crc16((const uint8_t *)buf, (uint16_t)pos);
        char     crc_str[16];
        uint16_t n;
        (void)snprintf(crc_str, sizeof(crc_str), "%cCRC%04X", SDI12_CRC_SEP,
                       (unsigned)crc);
        n = (uint16_t)strlen(crc_str);
        if ((uint16_t)(pos + n) < (uint16_t)sizeof(buf)) {
            memcpy(&buf[pos], crc_str, n);
            pos = (uint16_t)(pos + n);
        }
    }
    buf[pos] = '\0';
    Sdi_Send(port, buf);
}

/* --- Расширенные команды aO* --- */

static void Sdi_SaveAndSync(void)
{
    const AppConfig_t *cfg = Config_Get();
    Proto_SetAddress(cfg->addr);
    if (Proto_Iface_GetLine() != cfg->line)   { (void)Proto_Iface_SetLine(cfg->line); }
    if (Proto_Iface_GetProto() != cfg->proto) { (void)Proto_Iface_SetProto(cfg->proto); }
    if (Proto_Iface_GetBaudIdx() != cfg->baud) { (void)Proto_Iface_SetBaudIdx(cfg->baud); }
    (void)Config_Save();
}

static uint8_t Sdi_HandleExt(Proto_Port_t port, const char *cmd)
{
    const AppConfig_t *cfg = Config_Get();
    AppConfig_t       *mcfg = Config_GetMutable();
    char               buf[32];
    uint8_t            addr = (uint8_t)Proto_GetAddress();

    /* aOOV! — версия ПО: a + acc.cc.c, например 0V1.00.00. */
    if (Sdi_CmdIs(cmd, "OOV")) {
        (void)snprintf(buf, sizeof(buf), "%c%s", addr, PROTO_SDI12_VERSION);
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOUT[b]! — единицы температуры (0=°C, 1=°F). */
    if ((cmd[0] == 'O') && (cmd[1] == 'U') && (cmd[2] == 'T')) {
        if (cmd[3] == '\0') {
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)cfg->temp_unit);
        } else if ((cmd[3] >= '0') && (cmd[3] <= '1') && (cmd[4] == '\0')) {
            mcfg->temp_unit = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)mcfg->temp_unit);
        } else { return 1U; }
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOUI[b]! — единицы интенсивности (0=мм/мин, 1=мм/ч, 2=дюйм/мин, 3=дюйм/ч). */
    if ((cmd[0] == 'O') && (cmd[1] == 'U') && (cmd[2] == 'I')) {
        if (cmd[3] == '\0') {
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)cfg->int_unit);
        } else if ((cmd[3] >= '0') && (cmd[3] <= '3') && (cmd[4] == '\0')) {
            mcfg->int_unit = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)mcfg->int_unit);
        } else { return 1U; }
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOCI[b]! — частота импульсов (0=5 Гц, 1=2 Гц). */
    if ((cmd[0] == 'O') && (cmd[1] == 'C') && (cmd[2] == 'I')) {
        if (cmd[3] == '\0') {
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)cfg->pulse_freq);
        } else if ((cmd[3] >= '0') && (cmd[3] <= '1') && (cmd[4] == '\0')) {
            mcfg->pulse_freq = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)mcfg->pulse_freq);
        } else { return 1U; }
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOSI[b]! — импульсный коэффициент (0=0.05, 1=0.1, 2=0.2 мм). */
    if ((cmd[0] == 'O') && (cmd[1] == 'S') && (cmd[2] == 'I')) {
        if (cmd[3] == '\0') {
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)cfg->pulse_coeff);
        } else if ((cmd[3] >= '0') && (cmd[3] <= '2') && (cmd[4] == '\0')) {
            mcfg->pulse_coeff = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)mcfg->pulse_coeff);
        } else { return 1U; }
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOCH*, aOCL, aOCM, aOCR — режимы и интерфейс. */
    if ((cmd[0] == 'O') && (cmd[1] == 'C') && (cmd[2] == 'H')) {
        const char *p = &cmd[3];

        /* Параметры режима обогрева. */
        if ((p[0] == 'S') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c%+d", addr, (int)cfg->temp_target);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'S') && (p[1] != '\0')) {
            /* aOCHSpb: p — знак (+/-), b — цифра (+2..+9). */
            if (((p[1] == '+') || (p[1] == '-')) && (p[2] >= '0') && (p[2] <= '9') &&
                (p[3] == '\0')) {
                int32_t v = (int32_t)(p[2] - '0');
                if ((v >= 2) && (v <= 9)) {
                    mcfg->temp_target = (int16_t)v;
                    Sdi_SaveAndSync();
                }
            }
            (void)snprintf(buf, sizeof(buf), "%c%+d", addr, (int)mcfg->temp_target);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'G') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c%+03d", addr, (int)cfg->temp_min);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'G') && (p[1] != '\0')) {
            /* aOCHGpbb: p — знак (+/-), bb — две цифры (-40..+9). */
            if (((p[1] == '+') || (p[1] == '-')) && (p[2] >= '0') && (p[2] <= '9') &&
                (p[3] >= '0') && (p[3] <= '9') && (p[4] == '\0')) {
                int32_t v = (int32_t)(p[2] - '0') * 10 + (int32_t)(p[3] - '0');
                if (p[1] == '-') { v = -v; }
                if ((v >= -40) && (v <= 9)) {
                    mcfg->temp_min = (int16_t)v;
                    Sdi_SaveAndSync();
                }
            }
            (void)snprintf(buf, sizeof(buf), "%c%+03d", addr, (int)mcfg->temp_min);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'D') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c%04u", addr, (unsigned)cfg->after_run_min);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'D') && (p[1] != '\0')) {
            int32_t v = 0;
            if ((p[1] >= '0') && (p[1] <= '9') && (p[2] >= '0') && (p[2] <= '9') &&
                (p[3] >= '0') && (p[3] <= '9') && (p[4] >= '0') && (p[4] <= '9') &&
                (p[5] == '\0')) {
                (void)Sdi_ReadInt(&p[1], 4U, &v);
                if ((v >= 1) && (v <= 1440)) {
                    mcfg->after_run_min = (uint16_t)v;
                    Sdi_SaveAndSync();
                }
            }
            (void)snprintf(buf, sizeof(buf), "%c%04u", addr, (unsigned)mcfg->after_run_min);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'Z') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c%02u:%02u:%02u", addr,
                           (unsigned)cfg->nws_h, (unsigned)cfg->nws_m,
                           (unsigned)cfg->nws_s);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'Z') && (p[1] != '\0')) {
            int32_t hh = 0, mm = 0, ss = 0;
            /* hh:mm:ss — 8 символов после 'Z'. */
            if ((p[3] == ':') && (p[6] == ':') && (p[9] == '\0') &&
                Sdi_ReadInt(&p[1], 2U, &hh) && Sdi_ReadInt(&p[4], 2U, &mm) &&
                Sdi_ReadInt(&p[7], 2U, &ss) &&
                (hh <= 23) && (mm <= 59) && (ss <= 59)) {
                mcfg->nws_h = (uint8_t)hh;
                mcfg->nws_m = (uint8_t)mm;
                mcfg->nws_s = (uint8_t)ss;
                Sdi_SaveAndSync();
            }
            (void)snprintf(buf, sizeof(buf), "%c%02u:%02u:%02u", addr,
                           (unsigned)mcfg->nws_h, (unsigned)mcfg->nws_m,
                           (unsigned)mcfg->nws_s);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'T') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c%04u", addr, (unsigned)cfg->self_test_min);
            Sdi_Send(port, buf);
            return 1U;
        }
        if ((p[0] == 'T') && (p[1] != '\0')) {
            int32_t v = 0;
            if ((p[1] >= '0') && (p[1] <= '9') && (p[2] >= '0') && (p[2] <= '9') &&
                (p[3] >= '0') && (p[3] <= '9') && (p[4] >= '0') && (p[4] <= '9') &&
                (p[5] == '\0')) {
                (void)Sdi_ReadInt(&p[1], 4U, &v);
                if ((v >= 1) && (v <= 10080)) {
                    mcfg->self_test_min = (uint16_t)v;
                    Sdi_SaveAndSync();
                }
            }
            (void)snprintf(buf, sizeof(buf), "%c%04u", addr, (unsigned)mcfg->self_test_min);
            Sdi_Send(port, buf);
            return 1U;
        }

        /* aOCH / aOCHb! — режим обогрева (0 выкл, 1..4). */
        if ((cmd[3] == '\0') || ((cmd[3] >= '0') && (cmd[3] <= '4') && (cmd[4] == '\0'))) {
            if (cmd[3] != '\0') {
                mcfg->heater_mode = (uint8_t)(cmd[3] - '0');
                Sdi_SaveAndSync();
            }
            (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)cfg->heater_mode);
            Sdi_Send(port, buf);
            return 1U;
        }
        return 1U;
    }

    /* aOCL[b]! — тип интерфейса: 0=SDI-12, 1=RS-485 2W, 2=RS-485 4W. */
    if ((cmd[0] == 'O') && (cmd[1] == 'C') && (cmd[2] == 'L')) {
        if ((cmd[3] >= '0') && (cmd[3] <= '2') && (cmd[4] == '\0')) {
            mcfg->line = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
        } else if (cmd[3] != '\0') { return 1U; }
        (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)Proto_Iface_GetLine());
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOCM[b]! — тип протокола: 0=SDI-12, 1=ASCII. */
    if ((cmd[0] == 'O') && (cmd[1] == 'C') && (cmd[2] == 'M')) {
        if ((cmd[3] >= '0') && (cmd[3] <= '1') && (cmd[4] == '\0')) {
            mcfg->proto = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
        } else if (cmd[3] != '\0') { return 1U; }
        (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)Proto_Iface_GetProto());
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOCR[b]! — скорость RS-485 ASCII: 0..6 (1200..115200). */
    if ((cmd[0] == 'O') && (cmd[1] == 'C') && (cmd[2] == 'R')) {
        if ((cmd[3] >= '0') && (cmd[3] <= '6') && (cmd[4] == '\0')) {
            mcfg->baud = (uint8_t)(cmd[3] - '0');
            Sdi_SaveAndSync();
        } else if (cmd[3] != '\0') { return 1U; }
        (void)snprintf(buf, sizeof(buf), "%c%u", addr, (unsigned)Proto_Iface_GetBaudIdx());
        Sdi_Send(port, buf);
        return 1U;
    }

    /* aOMR! — сброс Accu total NRT. */
    if (Sdi_CmdIs(cmd, "OMR")) {
        Proto_Ascii_AccuReset(1U);
        (void)snprintf(buf, sizeof(buf), "%c", addr);
        Sdi_Send(port, buf);
        return 1U;
    }

    return 0U;
}

/* --- Точка входа --- */

void Proto_Sdi12_Init(void)
{
    s_crc_mode = 0U;
    s_tx[0] = '\0';
}

uint8_t Proto_Sdi12_Handle(Proto_Port_t port, const char *line)
{
    const char *p;
    uint16_t    n;
    char        addr;
    char        local[64];

    if (line == NULL) { return 0U; }
    n = (uint16_t)strlen(line);
    if ((n < 2U) || (line[n - 1U] != '!')) { return 0U; }

    p = line;
    addr = *p++;

    /* '?' — запрос адреса (без адреса в начале). */
    if (addr == '?') {
        char buf[8];
        if ((p[0] == '!') && (p[1] == '\0')) {
            (void)snprintf(buf, sizeof(buf), "%c", Proto_GetAddress());
            Sdi_Send(port, buf);
        }
        return 1U;
    }

    /* Чужой адрес: на шине молчим, строка всё равно SDI-12. */
    if (addr != Proto_GetAddress()) { return 1U; }

    {
        uint16_t blen = (uint16_t)(n - 2U);   /* без адреса и '!' */
        if (blen >= (uint16_t)sizeof(local)) { return 1U; }
        memcpy(local, p, blen);
        local[blen] = '\0';

        /* Основные команды. */
        if (blen == 0U) {
            /* a! — активное подтверждение. */
            char buf[4];
            (void)snprintf(buf, sizeof(buf), "%c", addr);
            Sdi_Send(port, buf);
            return 1U;
        }
        if (strcmp(local, "I") == 0) {
            Sdi_AnswerId(port);
            return 1U;
        }
        if ((local[0] == 'A') && (blen == 2U)) {
            /* aAb! — смена адреса. */
            char new_addr = local[1];
            if ((new_addr >= '0') && (new_addr <= '9')) {
                AppConfig_t *mcfg = Config_GetMutable();
                mcfg->addr = new_addr;
                Proto_SetAddress(new_addr);
                (void)Config_Save();
            }
            {
                char buf[4];
                (void)snprintf(buf, sizeof(buf), "%c", Proto_GetAddress());
                Sdi_Send(port, buf);
            }
            return 1U;
        }
        if (strcmp(local, "M") == 0) {
            Sdi_AnswerMeasure(port, 9U, 0U, 0U);
            return 1U;
        }
        if (strcmp(local, "M1") == 0) {
            Sdi_AnswerMeasure(port, 3U, 0U, 0U);
            return 1U;
        }
        if (strcmp(local, "MC") == 0) {
            Sdi_AnswerMeasure(port, 9U, 1U, 0U);
            return 1U;
        }
        if (strcmp(local, "MC1") == 0) {
            Sdi_AnswerMeasure(port, 3U, 1U, 0U);
            return 1U;
        }
        if (strcmp(local, "C") == 0) {
            Sdi_AnswerMeasure(port, 9U, 0U, 1U);
            return 1U;
        }
        if (strcmp(local, "C1") == 0) {
            Sdi_AnswerMeasure(port, 3U, 0U, 1U);
            return 1U;
        }
        if (strcmp(local, "CC") == 0) {
            Sdi_AnswerMeasure(port, 9U, 1U, 1U);
            return 1U;
        }
        if (strcmp(local, "CC1") == 0) {
            Sdi_AnswerMeasure(port, 3U, 1U, 1U);
            return 1U;
        }
        if (strcmp(local, "D0") == 0) {
            Sdi_AnswerData(port, 0U);
            return 1U;
        }
        if (strcmp(local, "D1") == 0) {
            Sdi_AnswerData(port, 1U);
            return 1U;
        }
        if (strcmp(local, "D2") == 0) {
            Sdi_AnswerData(port, 2U);
            return 1U;
        }
        if (strcmp(local, "D01") == 0) {
            Sdi_AnswerData(port, 3U);
            return 1U;
        }

        /* Расширенные команды aO*. */
        if ((local[0] == 'O') && (Sdi_HandleExt(port, local) != 0U)) {
            return 1U;
        }

        /* Прочие SDI-12 команды на нашей шине молча игнорируем. */
        return 1U;
    }
}
