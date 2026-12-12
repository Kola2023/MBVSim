// CRC-16/MODBUS (полином 0xA001, начальное значение 0xFFFF) и LRC для ASCII.
// Табличная реализация: ~1 такт на байт, без ветвлений.
#pragma once

#include <cstdint>
#include <cstddef>

namespace mb {

extern const uint16_t kCrcTable[256];

inline uint16_t crc16(const uint8_t* p, size_t n, uint16_t crc = 0xFFFF) {
    while (n--) crc = uint16_t((crc >> 8) ^ kCrcTable[(crc ^ *p++) & 0xFF]);
    return crc;
}

// В кадре RTU CRC передаётся младшим байтом вперёд.
inline void crcAppend(uint8_t* buf, uint16_t& len) {
    uint16_t c = crc16(buf, len);
    buf[len++] = uint8_t(c & 0xFF);
    buf[len++] = uint8_t(c >> 8);
}

inline bool crcCheck(const uint8_t* buf, size_t len) {
    if (len < 3) return false;
    uint16_t c = crc16(buf, len - 2);
    return (buf[len - 2] == uint8_t(c & 0xFF)) && (buf[len - 1] == uint8_t(c >> 8));
}

// LRC для Modbus ASCII: сумма байт по модулю 256, затем дополнение до двух.
inline uint8_t lrc(const uint8_t* p, size_t n) {
    uint8_t s = 0;
    while (n--) s = uint8_t(s + *p++);
    return uint8_t(uint8_t(~s) + 1);
}

}  // namespace mb
