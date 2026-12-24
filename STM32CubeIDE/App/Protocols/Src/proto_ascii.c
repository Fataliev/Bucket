#include "proto_ascii.h"
#include "config_store.h"
#include "status.h"
#include <stdio.h>
#include <string.h>

#define PROTO_ASCII_TX_MAX   256U
#define PROTO_ASCII_VAL_MAX   32U

/* CRC по ТЗ 2.4.4: CRC-16/IBM-SDLC (CRC-CCITT False).
   Полином 0x1021, Init 0xFFFF, RefIn/RefOut False, XorOut 0x0000.
   Макрос позволяет заменить Init после проверки на реальном приборе. */
#ifndef PROTO_ASCII_CRC_INIT
#define PROTO_ASCII_CRC_INIT 0xFFFFU
#endif

#define PROTO_ASCII_SERIAL   "378742"
#define PROTO_ASCII_VERSION  "V1.00.00"
#define PROTO_ASCII_DEVVER   "200"
#define PROTO_ASCII_HWIDX    "H0"
#define PROTO_ASCII_PCB      "800380018"
#define PROTO_ASCII_SENSOR   "31296216"

static char     s_last[PROTO_ASCII_TX_MAX];
static uint16_t s_last_len = 0U;

/* --- Слабые хуки: перекрываются реальными модулями в Блоке 6 --- */
__attribute__((weak)) void Proto_Ascii_GetData(Proto_Ascii_Data_t *d)
{
    /* Заглушка до weight_math / accu_logic / status. */
    memset(d, 0, sizeof(*d));
    d->intensity_dec = 2U;
    d->accu_dec      = 2U;
    d->bucket_dec    = 2U;
}

__attribute__((weak)) void Proto_Ascii_AccuReset(uint8_t total_only)
{
    (void)total_only;
}

__attribute__((weak)) void Proto_Ascii_HeaterSet(uint8_t on)
{
    (void)on;
}

/* --- CRC-16/IBM-SDLC --- */
uint16_t Proto_Ascii_Crc16(const uint8_t *data, uint16_t len)
{
    uint16_t crc = (uint16_t)PROTO_ASCII_CRC_INIT;
    uint16_t i;
    uint8_t  bit;

    for (i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (bit = 0U; bit < 8U; bit++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/* Форматирование числа с фиксированной точкой и знаком.
   milli — значение в тысячных; dec — знаков после запятой (1..3).
   Округление половины вверх (round half up). */
void Proto_Ascii_FmtMilli(char *dst, uint32_t dst_size, int32_t milli, uint8_t dec)
{
    uint32_t mag;
    uint32_t ip;
    uint32_t fp;
    char     sign;

    if (milli < 0) { sign = '-'; mag = (uint32_t)(-milli); }
    else           { sign = '+'; mag = (uint32_t)milli; }

    ip = mag / 1000U;
    fp = mag % 1000U;

    if (dec == 1U) {
        fp = (fp + 50U) / 100U;
    } else if (dec == 2U) {
        fp = (fp + 5U) / 10U;
    }
    if (fp >= (dec == 1U ? 10U : (dec == 2U ? 100U : 1000U))) {
        fp = 0U;
        ip++;
    }

    if (dec == 1U) {
        (void)snprintf(dst, dst_size, "%c%lu.%01lu", sign,
                       (unsigned long)ip, (unsigned long)fp);
    } else if (dec == 2U) {
        (void)snprintf(dst, dst_size, "%c%lu.%02lu", sign,
                       (unsigned long)ip, (unsigned long)fp);
    } else {
        (void)snprintf(dst, dst_size, "%c%lu.%03lu", sign,
                       (unsigned long)ip, (unsigned long)fp);
    }
}

void Proto_Ascii_FmtInt(char *dst, uint32_t dst_size, int32_t v)
{
    if (v < 0) {
        (void)snprintf(dst, dst_size, "-%ld", (long)(-v));
    } else {
        (void)snprintf(dst, dst_size, "+%ld", (long)v);
    }
}

/* Добавить строку в буфер с проверкой длины. */
static uint16_t Ascii_Append(char *buf, uint16_t pos, uint16_t max,
                             const char *s)
{
    uint16_t n = (uint16_t)strlen(s);
    if ((uint16_t)(pos + n) >= max) { n = (uint16_t)(max - pos - 1U); }
    memcpy(&buf[pos], s, n);
    pos = (uint16_t)(pos + n);
    buf[pos] = '\0';
    return pos;
}

static void Ascii_Send(Proto_Port_t port, uint16_t len)
{
    if (len == 0U) { return; }
    Proto_SendBuf(port, (const uint8_t *)s_last, len);
}

/* Собрать значения M (12 полей; count = 9 для M, 12 для E) в payload. */
static uint16_t Ascii_BuildPayload(char *buf, uint16_t max, char sep,
                                   const Proto_Ascii_Data_t *d, uint8_t extended)
{
    char     val[PROTO_ASCII_VAL_MAX];
    uint16_t pos = 0U;
    uint8_t  i;
    const uint8_t total = (extended != 0U) ? 12U : 9U;

    for (i = 0U; i < total; i++) {
        switch (i) {
            case 0U: Proto_Ascii_FmtMilli(val, sizeof(val), d->intensity_m, d->intensity_dec); break;
            case 1U: Proto_Ascii_FmtMilli(val, sizeof(val), d->accu_rt_m,  d->accu_dec); break;
            case 2U: Proto_Ascii_FmtMilli(val, sizeof(val), d->accu_nrt_m, d->accu_dec); break;
            case 3U: Proto_Ascii_FmtMilli(val, sizeof(val), d->accu_total_m, d->accu_dec); break;
            case 4U: Proto_Ascii_FmtMilli(val, sizeof(val), d->bucket_rt_m,  d->bucket_dec); break;
            case 5U: Proto_Ascii_FmtMilli(val, sizeof(val), d->bucket_nrt_m, d->bucket_dec); break;
            case 6U: Proto_Ascii_FmtMilli(val, sizeof(val), d->temp_load_m, 1U); break;
            case 7U: Proto_Ascii_FmtInt(val, sizeof(val), d->heater_status); break;
            case 8U: Proto_Ascii_FmtInt(val, sizeof(val), d->device_status); break;
            case 9U: Proto_Ascii_FmtMilli(val, sizeof(val), d->temp_electronics_m, 1U); break;
            case 10U: Proto_Ascii_FmtMilli(val, sizeof(val), d->supply_voltage_m, 1U); break;
            default: Proto_Ascii_FmtMilli(val, sizeof(val), d->temp_orifice_m, 1U); break;
        }
        if (i > 0U) {
            char sep_s[2] = { sep, '\0' };
            pos = Ascii_Append(buf, pos, max, sep_s);
        }
        pos = Ascii_Append(buf, pos, max, val);
    }
    return pos;
}

/* Пересчёт базовых величин (мм/мин, мм, °C) в единицы конфигурации aOUI/aOUT. */
static void Ascii_ApplyUnits(Proto_Ascii_Data_t *d)
{
    const AppConfig_t *cfg = Config_Get();
    uint8_t unit = cfg->int_unit;
    uint8_t tu = cfg->temp_unit;

    if (unit == 1U) {
        d->intensity_m = d->intensity_m * 60L;
    } else if (unit == 2U) {
        d->intensity_m = (int32_t)(((uint64_t)d->intensity_m * 1000ULL + 12700ULL) / 25400ULL);
    } else if (unit == 3U) {
        d->intensity_m = (int32_t)(((uint64_t)d->intensity_m * 60000ULL + 12700ULL) / 25400ULL);
    }
    if (unit >= 2U) {
        d->accu_rt_m    = (int32_t)(((uint64_t)d->accu_rt_m * 1000ULL + 12700ULL) / 25400ULL);
        d->accu_nrt_m   = (int32_t)(((uint64_t)d->accu_nrt_m * 1000ULL + 12700ULL) / 25400ULL);
        d->accu_total_m = (int32_t)(((uint64_t)d->accu_total_m * 1000ULL + 12700ULL) / 25400ULL);
        d->bucket_rt_m  = (int32_t)(((uint64_t)d->bucket_rt_m * 1000ULL + 12700ULL) / 25400ULL);
        d->bucket_nrt_m = (int32_t)(((uint64_t)d->bucket_nrt_m * 1000ULL + 12700ULL) / 25400ULL);
        d->accu_dec     = 3U;
        d->bucket_dec   = 3U;
    }
    d->intensity_dec = (unit >= 2U) ? 3U : 2U;

    if (tu == 1U) {
        d->temp_load_m        = (int32_t)(d->temp_load_m * 9 / 5) + 32000;
        d->temp_electronics_m = (int32_t)(d->temp_electronics_m * 9 / 5) + 32000;
        d->temp_orifice_m     = (int32_t)(d->temp_orifice_m * 9 / 5) + 32000;
    }
}

/* Сформировать ответ на M/E/MCRC/ECRC. */
static void Ascii_AnswerMeas(Proto_Port_t port, char sep,
                             uint8_t extended, uint8_t with_crc)
{
    Proto_Ascii_Data_t d;
    char     payload[PROTO_ASCII_TX_MAX];
    char     crc_str[16];
    char     sep_s[2] = { sep, '\0' };
    uint16_t len;

    Proto_Ascii_GetData(&d);
    Ascii_ApplyUnits(&d);
    Status_ClearResetCause();    /* +4/+8 выданы в этом ответе */
    Proto_Ascii_AccuReset(0U);   /* M/E сбрасывают Accu RT/NRT и Accu NRT (не total) */

    len = Ascii_BuildPayload(payload, sizeof(payload), sep, &d, extended);

    if (with_crc != 0U) {
        uint16_t crc = Proto_Ascii_Crc16((const uint8_t *)payload, len);
        (void)snprintf(crc_str, sizeof(crc_str), "CRC%04X", (unsigned)crc);
        len = Ascii_Append(payload, len, sizeof(payload), sep_s);
        len = Ascii_Append(payload, len, sizeof(payload), crc_str);
        len = Ascii_Append(payload, len, sizeof(payload), sep_s);
    } else if (extended != 0U) {
        /* По руководству Pluvio (стр. 52) ответ E оканчивается разделителем. */
        len = Ascii_Append(payload, len, sizeof(payload), sep_s);
    }

    /* Добавляем CRLF и сохраняем для RPT. */
    if ((uint16_t)(len + 2U) >= sizeof(s_last)) { len = (uint16_t)(sizeof(s_last) - 3U); }
    memcpy(s_last, payload, len);
    s_last[len]      = '\r';
    s_last[len + 1U] = '\n';
    s_last_len       = (uint16_t)(len + 2U);
    Ascii_Send(port, s_last_len);
}

static void Ascii_AnswerText(Proto_Port_t port, const char *text)
{
    uint16_t n = (uint16_t)strlen(text);
    if ((uint16_t)(n + 2U) >= sizeof(s_last)) { n = (uint16_t)(sizeof(s_last) - 3U); }
    memcpy(s_last, text, n);
    s_last[n]      = '\r';
    s_last[n + 1U] = '\n';
    s_last_len     = (uint16_t)(n + 2U);
    Ascii_Send(port, s_last_len);
}

static uint8_t Ascii_CharUpper(char c)
{
    if ((c >= 'a') && (c <= 'z')) { c = (char)(c - 'a' + 'A'); }
    return (uint8_t)c;
}

static uint8_t Ascii_StartsWith(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (*s == '\0') { return 0U; }
        if (Ascii_CharUpper(*s) != Ascii_CharUpper(*prefix)) { return 0U; }
        s++;
        prefix++;
    }
    return 1U;
}

void Proto_Ascii_Init(void)
{
    s_last[0] = '\0';
    s_last_len = 0U;
}

uint8_t Proto_Ascii_Handle(Proto_Port_t port, const char *line)
{
    const char *p;
    char        sep = ';';
    uint16_t    n;

    if (line == NULL) { return 0U; }
    /* SDI-12 команды заканчиваются '!' — их не перехватываем. */
    n = (uint16_t)strlen(line);
    if (n == 0U) { return 0U; }
    if (line[n - 1U] == '!') { return 0U; }

    /* Пропускаем ведущие пробелы/табуляцию, но не сам разделитель после M/E. */
    p = line;
    while ((*p == ' ') || (*p == '\t')) { p++; }
    if (*p == '\0') { return 0U; }

    /* MCRC / ECRC — проверяем раньше M/E. */
    if (Ascii_StartsWith(p, "MCRC")) {
        p += 4;
        if (*p != '\0') { sep = *p; }
        Ascii_AnswerMeas(port, sep, 0U, 1U);
        return 1U;
    }
    if (Ascii_StartsWith(p, "ECRC")) {
        p += 4;
        if (*p != '\0') { sep = *p; }
        Ascii_AnswerMeas(port, sep, 1U, 1U);
        return 1U;
    }

    /* RPT — повтор последнего ответа (без пересчёта). */
    if (Ascii_StartsWith(p, "RPT") && (p[3] == '\0' || p[3] == ' ' || p[3] == '\t')) {
        if (s_last_len != 0U) { Ascii_Send(port, s_last_len); }
        return 1U;
    }

    /* M[sep] / E[sep]. */
    if ((Ascii_CharUpper(p[0]) == 'M') &&
        ((p[1] == '\0') || (p[1] == ';') || (p[1] == ',') || (p[1] == ' ') ||
         ((p[1] != '\0') && (p[1] != '!')))) {
        /* Для одиночной 'M' без разделителя используем ';' по умолчанию. */
        if (p[1] != '\0') { sep = p[1]; }
        Ascii_AnswerMeas(port, sep, 0U, 0U);
        return 1U;
    }
    if ((Ascii_CharUpper(p[0]) == 'E') &&
        ((p[1] == '\0') || (p[1] == ';') || (p[1] == ',') || (p[1] == ' ') ||
         ((p[1] != '\0') && (p[1] != '!')))) {
        if (p[1] != '\0') { sep = p[1]; }
        Ascii_AnswerMeas(port, sep, 1U, 0U);
        return 1U;
    }

    /* R / W / S / I — строго одиночная буква (возможны хвостовые пробелы). */
    if (p[0] != '\0') {
        char c = (char)Ascii_CharUpper(p[0]);
        const char *rest = &p[1];
        while ((*rest == ' ') || (*rest == '\t')) { rest++; }
        if (*rest == '\0') {
            if (c == 'R') {
                Proto_Ascii_AccuReset(1U);   /* только Accu total NRT */
                Ascii_AnswerText(port, "OK");
                return 1U;
            }
            if (c == 'W') {
                Proto_Ascii_HeaterSet(1U);
                Ascii_AnswerText(port, "Heater on");
                return 1U;
            }
            if (c == 'S') {
                Proto_Ascii_HeaterSet(0U);
                Ascii_AnswerText(port, "Heater off");
                return 1U;
            }
            if (c == 'I') {
                char info[PROTO_ASCII_TX_MAX];
                (void)snprintf(info, sizeof(info), "%s;%s;%s;mm/min;%s;%s;%s",
                               PROTO_ASCII_SERIAL, PROTO_ASCII_VERSION,
                               PROTO_ASCII_DEVVER, PROTO_ASCII_HWIDX,
                               PROTO_ASCII_PCB, PROTO_ASCII_SENSOR);
                Ascii_AnswerText(port, info);
                return 1U;
            }
        }
    }

    return 0U;
}
