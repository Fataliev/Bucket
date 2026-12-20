#include "onewire_uart.h"
#include "periph_usart.h"
#include "main.h" // Для доступа к USART2
#include "platform_tick.h"

#define OW_UART USART2
#define OW_RESET_TIMEOUT_US    1000U  // Таймаут на сброс шины (1 мс)
#define OW_BIT_TIMEOUT_US      100U   // Таймаут на передачу/прием бита (100 мкс)
#define OW_ROM_SEARCH_TIMEOUT_US 10000U  // Таймаут поиска ROM (10 мс)

// Микросекундный таймер
static uint32_t s_ow_tick = 0;

void OW_Init(void) {
    // Инициализация системного таймера для таймаутов
    s_ow_tick = GetTick();
    // Дополнительная настройка не требуется, так как CubeMX уже настроил USART2 в Half-Duplex
}

// Таймер для измерения времени в микросекундах
static inline uint32_t ow_get_us(void) {
    return ((GetTick() - s_ow_tick) * 1000U);
}

// Функция для задержки в микросекундах
static void ow_delay_us(uint32_t us) {
    uint32_t start = ow_get_us();
    while ((ow_get_us() - start) < us) {
        // Неблокирующая задержка
    }
}

// Отправка одного бита (при 9600 бод)
static void ow_send_bit(uint8_t bit) {
    // Задержка перед передачей бита
    LL_USART_TransmitData8(OW_UART, bit ? 0xFF : 0x00);  
    while (!LL_USART_IsActiveFlag_TC(OW_UART));
    LL_USART_ClearFlag_TC(OW_UART);
}

// Получение одного бита
static uint8_t ow_read_bit(void) {
    // Выполняем передачу "1" чтобы установить линию под высокий уровень
    LL_USART_TransmitData8(OW_UART, 0xFF);
    while (!LL_USART_IsActiveFlag_TC(OW_UART));
    LL_USART_ClearFlag_TC(OW_UART);
    
    // Ждем приема и получаем бит
    uint32_t start = ow_get_us();
    while (!LL_USART_IsActiveFlag_RXNE(OW_UART)) {
        if ((ow_get_us() - start) > OW_BIT_TIMEOUT_US) {
            return 0;  
        }
    }
    
    uint8_t rx_byte = LL_USART_ReceiveData8(OW_UART);
    return (rx_byte & 0x01);
}

// Сброс шины (Reset Pulse)
uint8_t OW_Reset(void) {
    // Устанавливаем линию в 0 для сброса
    LL_USART_TransmitData8(OW_UART, 0x00);  
    while (!LL_USART_IsActiveFlag_TC(OW_UART));
    LL_USART_ClearFlag_TC(OW_UART);
    
    // Ждем ответа от датчика (Presence Pulse)
    // Для 1-Wire DS18B20 на 9600 бод сброс принимается примерно через 60 мкс
    ow_delay_us(60);
    
    // Проверяем ответ
    uint32_t start = ow_get_us();
    uint32_t timeout = 0;
    while (timeout++ < 10000) {  // Ограничиваем цикл 
        if (LL_USART_IsActiveFlag_RXNE(OW_UART)) {
            uint8_t rx_buf = LL_USART_ReceiveData8(OW_UART);
            // При наличии устройства возвращаем 1
            if (rx_buf == 0x00) {  // Считаем успешным Presence Pulse 
                return 1;  
            }
            break;
        }   
    }

    return 0;  // Нет ответа или таймаут
}

// Отправка байта
void OW_WriteByte(uint8_t byte) {
    for (int i = 0; i < 8; i++) {
        ow_send_bit(byte & 0x01);
        byte >>= 1;
    }
}

// Чтение байта
uint8_t OW_ReadByte(void) {
    uint8_t byte = 0;
    for (int i = 0; i < 8; i++) {
        if (ow_read_bit()) {
            byte |= (1 << i);
        }
    }
    return byte;
}

// Отправка и чтение бита (для поиска ROM)
uint8_t OW_ReadBit(void) {
    return ow_read_bit();
}

// Поиск устройства на шине (ROM Search)
uint8_t OW_SearchRom(uint8_t rom[8]) {
    // Пока всё как есть
    return 0;
}

// Вычисление CRC8 (Dallas OneWire CRC)
uint8_t OW_Crc8(const uint8_t *data, uint8_t len) {
    uint8_t crc = 0;
    uint8_t i, j;
    
    for (j = 0; j < len; j++) {
        uint8_t inbyte = data[j];
        for (i = 0; i < 8; i++) {
            uint8_t mix = (crc ^ inbyte) & 0x01;
            crc >>= 1;
            if (mix) {
                crc ^= 0x8C;
            }
            inbyte >>= 1;
        }
    }
    return crc;
}

// Чтение температуры с DS18B20
uint8_t OW_ReadTemperature(uint8_t rom[8], int32_t *temperature) {
    if (!OW_Reset()) {
        return 0;  // Нет ответа от датчика
    }
    
    // SKIP ROM командой пропускаем адрес
    OW_WriteByte(0xCC); // SKIP ROM
    
    // Запуск измерения температуры (CONVERT T)
    OW_WriteByte(0x44); 
    
    // Ждем завершения преобразования (обычно 750 мс) 
    ow_delay_us(750000);
    
    // Сброс шины и повторное подключение
    if (!OW_Reset()) {
        return 0;
    }
    
    // SKIP ROM снова 
    OW_WriteByte(0xCC);
    
    // Команда чтения памяти (READ SCRATCHPAD)
    OW_WriteByte(0xBE);
    
    // Читаем данные (9 байтов)
    uint8_t data[9];
    for (int i = 0; i < 9; i++) {
        data[i] = OW_ReadByte();
    }
    
    // Проверяем CRC
    uint8_t crc = OW_Crc8(data, 8);
    if (crc != data[8]) {
        return 0;  // CRC не совпадает
    }
    
    // Извлечение температуры из данных (первые 2 байта)
    int16_t temp_raw = (int16_t)((data[1] << 8) | data[0]);
    
    // Преобразование в миллиградусы
    // DS18B20 показывает значение в 16-битном формате, разрешение 0.0625°C
    *temperature = (int32_t)(temp_raw * 625 / 10);  // Конвертация в миллиградусы
    
    return 1;  // Успешно
}