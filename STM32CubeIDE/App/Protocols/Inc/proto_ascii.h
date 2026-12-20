#ifndef PROTO_ASCII_H
#define PROTO_ASCII_H

#include <stdint.h>
#include "proto_parser.h"

/* Значения, из которых собираются ответы M/E.
   Масштаб: *_m — тысячные доли единицы (0.001), статусы — целые маски.
   Заполняется через Proto_Ascii_GetData() (в Блоке 6 — weight_math/accu_logic/status). */
typedef struct {
    int32_t intensity_m;         /* Intensity RT                    */
    int32_t accu_rt_m;           /* Accu RT/NRT                     */
    int32_t accu_nrt_m;          /* Accu NRT                        */
    int32_t accu_total_m;        /* Accu total NRT                  */
    int32_t bucket_rt_m;         /* Bucket RT                       */
    int32_t bucket_nrt_m;        /* Bucket NRT                      */
    int32_t temp_load_m;         /* Temperature load cell           */
    int32_t heater_status;       /* Heater status (маска)           */
    int32_t device_status;       /* Device status (маска)           */
    int32_t temp_electronics_m;  /* Temperature electronics unit    */
    int32_t supply_voltage_m;    /* Supply voltage                  */
    int32_t temp_orifice_m;      /* Temperature orifice ring rim    */
    uint8_t intensity_dec;       /* знаков после запятой: 2 (мм) / 3 (дюйм) */
    uint8_t accu_dec;            /* 2 / 3                           */
    uint8_t bucket_dec;          /* 2 / 3                           */
} Proto_Ascii_Data_t;

/* Инициализация модуля. */
void Proto_Ascii_Init(void);

/* Разбор команды ASCII (M/E/MCRC/ECRC/RPT/R/W/S/I).
   Возвращает 1, если строка распознана и обработана. */
uint8_t Proto_Ascii_Handle(Proto_Port_t port, const char *line);

/* CRC-16/IBM-SDLC (poly 0x1021, init 0xFFFF, без отражения, xor 0). */
uint16_t Proto_Ascii_Crc16(const uint8_t *data, uint16_t len);

/* Форматирование чисел с фиксированной точкой и знаком (общие для ASCII/SDI-12).
   milli — значение в тысячных; dec — знаков после запятой (1..3).
   Округление половины вверх (round half up), без ведущих нулей. */
void Proto_Ascii_FmtMilli(char *dst, uint32_t dst_size, int32_t milli, uint8_t dec);
void Proto_Ascii_FmtInt(char *dst, uint32_t dst_size, int32_t v);

/* Слабые хуки данных (перекрываются реальной реализацией в App/Measurement). */
void Proto_Ascii_GetData(Proto_Ascii_Data_t *d);
void Proto_Ascii_AccuReset(uint8_t total_only);
void Proto_Ascii_HeaterSet(uint8_t on);

#endif /* PROTO_ASCII_H */
