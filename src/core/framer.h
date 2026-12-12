// Сборка и разбор кадров Modbus: RTU (пауза t3.5 + CRC16), ASCII (':' … CRLF
// + LRC) и TCP (заголовок MBAP). Логика не зависит от источника байт — её
// используют и COM-порт, и сокет, и тесты.
#pragma once

#include "types.h"

#include <vector>

namespace mb {

// Извлечённый кадр. Указатели действительны до следующего вызова next()/push().
struct Frame {
    uint8_t        unit   = 0;      // адрес slave / Unit ID
    uint16_t       tid    = 0;      // Transaction ID (только TCP)
    uint16_t       pid    = 0;      // Protocol ID   (только TCP)
    const uint8_t* pdu    = nullptr;
    uint16_t       pduLen = 0;
    const uint8_t* raw    = nullptr;  // весь кадр — для монитора трафика
    uint16_t       rawLen = 0;
    bool           crcOk  = true;     // для ASCII — корректность LRC
    bool           lenOk  = true;     // структура кадра непротиворечива
};

// Ожидаемая полная длина RTU-кадра по уже принятым байтам.
// Возвращает 0, если длину пока определить нельзя.
int rtuExpectedLen(const uint8_t* buf, size_t have, Role role);

// ---------------------------------------------------------- FrameAssembler --
class FrameAssembler {
public:
    void configure(Mode m, Role r) { mode_ = m; role_ = r; reset(); }
    void reset() { buf_.clear(); gap_ = false; }

    Mode mode() const { return mode_; }
    Role role() const { return role_; }

    // Сигнал о паузе на линии (>= t3.5) — граница RTU-кадра.
    void onGap() { if (!buf_.empty()) gap_ = true; }

    void push(const uint8_t* p, size_t n) { buf_.insert(buf_.end(), p, p + n); }

    // Извлечь очередной готовый кадр. Возвращает false, если данных мало.
    bool next(Frame& f);

    size_t buffered() const { return buf_.size(); }
    // Отбросить накопленный «мусор» (например, по таймауту ожидания ответа).
    std::vector<uint8_t> takeGarbage() { auto g = buf_; buf_.clear(); gap_ = false; return g; }

private:
    bool nextRtu(Frame& f);
    bool nextAscii(Frame& f);
    bool nextTcp(Frame& f);
    void consume(size_t n);

    Mode mode_ = MODE_RTU;
    Role role_ = ROLE_SLAVE;
    bool gap_  = false;
    std::vector<uint8_t> buf_;
    std::vector<uint8_t> frame_;   // копия текущего кадра (raw)
    std::vector<uint8_t> pdu_;     // декодированный PDU (для ASCII)
};

// ------------------------------------------------------------- Передача -----
// Собрать ADU из PDU. out должен вмещать kMaxAduAscii байт.
// Возвращает длину ADU (0 при ошибке).
uint16_t buildAdu(Mode m, uint8_t unit, uint16_t tid,
                  const uint8_t* pdu, uint16_t pduLen, uint8_t* out);

// ------------------------------------------------------------- Тайминги -----
// Межкадровая пауза t3.5 в микросекундах для заданной скорости и формата.
// bitsPerChar — обычно 11 (старт + 8 данных + чётность + стоп).
uint32_t t35Micros(uint32_t baud, int bitsPerChar = 11);
uint32_t t15Micros(uint32_t baud, int bitsPerChar = 11);
// Время передачи n байт, мкс.
uint32_t charTimeMicros(uint32_t baud, int bitsPerChar, uint32_t n);

}  // namespace mb
