#ifndef ONEWIRE_UART_H
#define ONEWIRE_UART_H

#include <stdint.h>

// Инициализация
void OW_Init(void);

// Сброс шины (Reset Pulse). Возвращает 1, если датчик присутствует (Presence Pulse), иначе 0.
uint8_t OW_Reset(void);

// Отправка байта
void OW_WriteByte(uint8_t byte);

// Чтение байта
uint8_t OW_ReadByte(void);

// Отправка и чтение бита (для поиска ROM)
uint8_t OW_ReadBit(void);

// Поиск ROM на шине
uint8_t OW_SearchRom(uint8_t rom[8]);

// CRC8 (Dallas OneWire)
uint8_t OW_Crc8(const uint8_t *data, uint8_t len);

// Чтение температуры с DS18B20 (результат в тысячных °C)
uint8_t OW_ReadTemperature(uint8_t rom[8], int32_t *temperature);

#endif // ONEWIRE_UART_H
