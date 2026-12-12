// MBVSim — симулятор устройств Modbus (slave/master), RTU / ASCII / TCP.
// Базовые типы и константы протокола.
#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace mb {

// ---- Пределы протокола (MODBUS Application Protocol V1.1b3) -----------------
inline constexpr size_t kMaxPdu      = 253;  // макс. размер PDU
inline constexpr size_t kMaxAduRtu   = 256;  // addr(1) + PDU(253) + CRC(2)
inline constexpr size_t kMaxAduTcp   = 260;  // MBAP(7) + PDU(253)
inline constexpr size_t kMaxAduAscii = 513;  // ':' + 2*(1+253+1) + CRLF

// ---- Коды функций ----------------------------------------------------------
enum Fc : uint8_t {
    FC_READ_COILS            = 0x01,
    FC_READ_DISCRETE_INPUTS  = 0x02,
    FC_READ_HOLDING          = 0x03,
    FC_READ_INPUT            = 0x04,
    FC_WRITE_SINGLE_COIL     = 0x05,
    FC_WRITE_SINGLE_REG      = 0x06,
    FC_READ_EXCEPTION_STATUS = 0x07,
    FC_DIAGNOSTICS           = 0x08,
    FC_GET_COMM_EVENT_CNT    = 0x0B,
    FC_GET_COMM_EVENT_LOG    = 0x0C,
    FC_WRITE_MULTI_COILS     = 0x0F,
    FC_WRITE_MULTI_REGS      = 0x10,
    FC_REPORT_SERVER_ID      = 0x11,
    FC_READ_FILE_RECORD      = 0x14,
    FC_WRITE_FILE_RECORD     = 0x15,
    FC_MASK_WRITE_REG        = 0x16,
    FC_RW_MULTI_REGS         = 0x17,
    FC_READ_FIFO_QUEUE       = 0x18,
    FC_ENCAPSULATED          = 0x2B,  // MEI; 0x2B/0x0E = Read Device Identification
};

// ---- Коды исключений -------------------------------------------------------
enum Ex : uint8_t {
    EX_NONE                 = 0x00,
    EX_ILLEGAL_FUNCTION     = 0x01,
    EX_ILLEGAL_DATA_ADDRESS = 0x02,
    EX_ILLEGAL_DATA_VALUE   = 0x03,
    EX_SERVER_FAILURE       = 0x04,
    EX_ACKNOWLEDGE          = 0x05,
    EX_SERVER_BUSY          = 0x06,
    EX_NEGATIVE_ACK         = 0x07,
    EX_MEMORY_PARITY        = 0x08,
    EX_GATEWAY_PATH         = 0x0A,
    EX_GATEWAY_TARGET       = 0x0B,
};

const char* excName(uint8_t code);
const char* fcName(uint8_t fc);

// ---- Подфункции диагностики (FC 08) ---------------------------------------
enum DiagSub : uint16_t {
    DIAG_RETURN_QUERY          = 0x00,
    DIAG_RESTART_COMM          = 0x01,
    DIAG_RETURN_DIAG_REG       = 0x02,
    DIAG_CHANGE_DELIMITER      = 0x03,
    DIAG_FORCE_LISTEN_ONLY     = 0x04,
    DIAG_CLEAR_COUNTERS        = 0x0A,
    DIAG_BUS_MSG_COUNT         = 0x0B,
    DIAG_BUS_COMM_ERR_COUNT    = 0x0C,
    DIAG_BUS_EXC_ERR_COUNT     = 0x0D,
    DIAG_SERVER_MSG_COUNT      = 0x0E,
    DIAG_SERVER_NORESP_COUNT   = 0x0F,
    DIAG_SERVER_NAK_COUNT      = 0x10,
    DIAG_SERVER_BUSY_COUNT     = 0x11,
    DIAG_BUS_OVERRUN_COUNT     = 0x12,
    DIAG_CLEAR_OVERRUN         = 0x14,
};

// ---- Режим обрамления кадра и роль узла ------------------------------------
enum Mode : uint8_t { MODE_RTU = 0, MODE_ASCII = 1, MODE_TCP = 2 };
enum Role : uint8_t { ROLE_SLAVE = 0, ROLE_MASTER = 1 };

const char* modeName(Mode m);

// ---- Таблицы данных --------------------------------------------------------
enum Table : uint8_t {
    TBL_COIL     = 0,  // 0x — Coils, чтение/запись, бит
    TBL_DISCRETE = 1,  // 1x — Discrete Inputs, только чтение, бит
    TBL_INPUT    = 2,  // 3x — Input Registers, только чтение, 16 бит
    TBL_HOLDING  = 3,  // 4x — Holding Registers, чтение/запись, 16 бит
    TBL_COUNT    = 4,
};

const char* tableName(Table t);
const char* tablePrefix(Table t);  // "0x" / "1x" / "3x" / "4x"

// ---- Небольшой буфер ADU без динамических выделений ------------------------
// Используется в горячем пути приёма/передачи: никаких malloc на кадр.
template <size_t N>
struct FixedBuf {
    uint8_t data[N];
    uint16_t len = 0;

    void clear() { len = 0; }
    bool empty() const { return len == 0; }
    size_t capacity() const { return N; }

    bool push(uint8_t b) {
        if (len >= N) return false;
        data[len++] = b;
        return true;
    }
    bool push16(uint16_t v) {  // big-endian, как в Modbus
        return push(uint8_t(v >> 8)) && push(uint8_t(v & 0xFF));
    }
    bool append(const uint8_t* p, size_t n) {
        if (len + n > N) return false;
        std::memcpy(data + len, p, n);
        len = uint16_t(len + n);
        return true;
    }
    uint8_t& operator[](size_t i) { return data[i]; }
    uint8_t operator[](size_t i) const { return data[i]; }
};

using PduBuf   = FixedBuf<kMaxPdu>;
using AduBuf   = FixedBuf<kMaxAduAscii>;

// ---- Чтение big-endian -----------------------------------------------------
inline uint16_t rd16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
inline uint32_t rd32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
inline void wr16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }

// ---- Форматы отображения регистров (как в Modbus Poll) ---------------------
enum Format : uint8_t {
    FMT_SIGNED = 0,     // int16
    FMT_UNSIGNED,       // uint16
    FMT_HEX,            // 0x0000
    FMT_BINARY,         // 0b...
    FMT_LONG,           // int32  (2 регистра)
    FMT_ULONG,          // uint32 (2 регистра)
    FMT_FLOAT,          // float32 (2 регистра)
    FMT_DOUBLE,         // float64 (4 регистра)
    FMT_LONGLONG,       // int64  (4 регистра)
    FMT_ULONGLONG,      // uint64 (4 регистра)
    FMT_ASCII,          // 2 символа на регистр
    FMT_COUNT
};

// Порядок слов/байт для многорегистровых значений.
enum ByteOrder : uint8_t {
    BO_BIG = 0,        // ABCD — старшее слово первым, big-endian внутри слова
    BO_LITTLE,         // DCBA — полный разворот
    BO_BIG_SWAP,       // BADC — старшее слово первым, байты в слове переставлены
    BO_LITTLE_SWAP,    // CDAB — младшее слово первым (Word swap), байты обычные
    BO_COUNT
};

int  formatRegCount(Format f);        // сколько регистров занимает значение
const char* formatName(Format f);
const char* byteOrderName(ByteOrder o);

// ------------------------------------------------ Чтение по частям ----------
// Некоторые устройства принимают за один запрос меньше 125 регистров, которые
// позволяет стандарт (интерфейс Modbus Plus у ABB Advant — 15), а на больше
// отвечают исключением. Тогда длинное чтение уходит несколькими запросами.
// Границы частей кратны unit — числу регистров одного значения (formatRegCount
// формата), чтобы значение float/int32/double не оказалось разрезано между
// двумя запросами, то есть прочитано из двух разных моментов.
struct RegChunk {
    uint16_t addr;
    uint16_t qty;
};
// limit = 0 или limit >= qty — один запрос целиком. Пусто, если одно значение
// не помещается в предел (limit < unit) или qty = 0.
std::vector<RegChunk> splitRegisterRead(uint16_t addr, uint16_t qty, uint16_t limit, int unit);

// ------------------------------------------------------- Разбор слова -------
// Регистр Modbus — это не только число: очень часто в одном слове лежат
// шестнадцать отдельных признаков, и наладчику нужен не «41029», а «бит 3
// включён». Поэтому разложение слова на биты живёт в ядре, а не в диалоге:
// им пользуются и окно «Биты слова», и показ значения, и тесты.
//
// Номер бита — как в документации на приборы: 0 — младший, 15 — старший.
inline bool wordBit(uint16_t v, int bit) {
    return bit >= 0 && bit < 16 && ((v >> bit) & 1u) != 0;
}
inline uint16_t wordSetBit(uint16_t v, int bit, bool on) {
    if (bit < 0 || bit >= 16) return v;
    const uint16_t m = uint16_t(1u << bit);
    return uint16_t(on ? (v | m) : (v & uint16_t(~m)));
}
inline uint16_t wordToggleBit(uint16_t v, int bit) {
    return wordSetBit(v, bit, !wordBit(v, bit));
}
// Слово из шестнадцати признаков: bits[0] — младший бит.
uint16_t wordFromBits(const bool bits[16]);
void     wordToBits(uint16_t v, bool bits[16]);
// «0000 0001 0010 0100» — по тетрадам, старший бит слева: так двоичное число
// читается глазами, а не пересчитывается по пальцам.
std::string wordBitsText(uint16_t v);
// Номера включённых битов: «0, 3, 7» (пусто — ни одного).
std::string wordBitsList(uint16_t v);
// Вес бита в слове: 1, 2, 4, … 32768.
inline uint32_t wordBitWeight(int bit) {
    return (bit >= 0 && bit < 16) ? (1u << bit) : 0u;
}

}  // namespace mb
