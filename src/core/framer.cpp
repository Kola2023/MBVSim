#include "framer.h"

#include "crc.h"

namespace mb {

// ---------------------------------------------------------------------------
// Предсказание длины RTU-кадра. Позволяет отдать кадр сразу, не дожидаясь
// паузы t3.5 — это заметно снижает задержку ответа на быстрых линиях.
// buf[0] — адрес, buf[1] — код функции.
int rtuExpectedLen(const uint8_t* b, size_t have, Role role) {
    if (have < 2) return 0;
    const uint8_t fc = b[1];

    if (fc & 0x80) return 5;  // исключение: addr + fc + code + CRC(2)

    if (role == ROLE_SLAVE) {
        switch (fc) {
            case FC_READ_COILS: case FC_READ_DISCRETE_INPUTS:
            case FC_READ_HOLDING: case FC_READ_INPUT:
            case FC_WRITE_SINGLE_COIL: case FC_WRITE_SINGLE_REG:
            case FC_DIAGNOSTICS:
                return 8;
            case FC_READ_EXCEPTION_STATUS:
            case FC_GET_COMM_EVENT_CNT: case FC_GET_COMM_EVENT_LOG:
            case FC_REPORT_SERVER_ID:
                return 4;
            case FC_WRITE_MULTI_COILS: case FC_WRITE_MULTI_REGS:
                return have < 7 ? 0 : int(9 + b[6]);
            case FC_READ_FILE_RECORD: case FC_WRITE_FILE_RECORD:
                return have < 3 ? 0 : int(5 + b[2]);
            case FC_MASK_WRITE_REG:
                return 10;
            case FC_RW_MULTI_REGS:
                return have < 11 ? 0 : int(13 + b[10]);
            case FC_READ_FIFO_QUEUE:
                return 6;
            case FC_ENCAPSULATED:
                return 7;   // addr + 2B + 0E + readCode + objectId + CRC(2)
            default:
                return 0;   // неизвестная функция — ждём паузу
        }
    }

    // Ответы устройства.
    switch (fc) {
        case FC_READ_COILS: case FC_READ_DISCRETE_INPUTS:
        case FC_READ_HOLDING: case FC_READ_INPUT:
        case FC_GET_COMM_EVENT_LOG: case FC_REPORT_SERVER_ID:
        case FC_READ_FILE_RECORD: case FC_WRITE_FILE_RECORD:
        case FC_RW_MULTI_REGS:
            return have < 3 ? 0 : int(5 + b[2]);
        case FC_WRITE_SINGLE_COIL: case FC_WRITE_SINGLE_REG:
        case FC_WRITE_MULTI_COILS: case FC_WRITE_MULTI_REGS:
        case FC_DIAGNOSTICS: case FC_GET_COMM_EVENT_CNT:
            return 8;
        case FC_READ_EXCEPTION_STATUS:
            return 5;
        case FC_MASK_WRITE_REG:
            return 10;
        case FC_READ_FIFO_QUEUE:
            return have < 4 ? 0 : int(6 + ((int(b[2]) << 8) | b[3]));
        default:
            return 0;   // 0x2B и прочее — только по паузе
    }
}

// ---------------------------------------------------------------------------
void FrameAssembler::consume(size_t n) {
    if (n >= buf_.size()) { buf_.clear(); gap_ = false; }
    else buf_.erase(buf_.begin(), buf_.begin() + ptrdiff_t(n));
}

bool FrameAssembler::next(Frame& f) {
    switch (mode_) {
        case MODE_RTU:   return nextRtu(f);
        case MODE_ASCII: return nextAscii(f);
        case MODE_TCP:   return nextTcp(f);
        default:         return false;
    }
}

bool FrameAssembler::nextRtu(Frame& f) {
    if (buf_.empty()) return false;

    size_t take = 0;
    const int need = rtuExpectedLen(buf_.data(), buf_.size(), role_);
    if (need > 0 && buf_.size() >= size_t(need) && crcCheck(buf_.data(), size_t(need))) {
        take = size_t(need);                 // кадр распознан по длине, CRC сошлась
    } else if (gap_) {
        take = buf_.size();                  // граница по паузе — отдаём как есть
    } else {
        if (buf_.size() > kMaxAduRtu * 2) {  // защита от «залипшего» мусора
            take = buf_.size();
        } else {
            return false;
        }
    }

    frame_.assign(buf_.begin(), buf_.begin() + ptrdiff_t(take));
    consume(take);

    f = Frame{};
    f.raw = frame_.data();
    f.rawLen = uint16_t(frame_.size());
    if (frame_.size() < 4) { f.crcOk = false; f.lenOk = false; return true; }
    f.crcOk = crcCheck(frame_.data(), frame_.size());
    f.unit  = frame_[0];
    f.pdu   = frame_.data() + 1;
    f.pduLen = uint16_t(frame_.size() - 3);
    f.lenOk = f.pduLen >= 1 && f.pduLen <= kMaxPdu;
    return true;
}

static inline int hexVal(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool FrameAssembler::nextAscii(Frame& f) {
    // Ищем ':' … CR LF
    size_t start = 0;
    while (start < buf_.size() && buf_[start] != ':') ++start;
    if (start > 0) consume(start);
    if (buf_.size() < 3) return false;

    size_t end = 1;
    while (end + 1 < buf_.size() && !(buf_[end] == '\r' && buf_[end + 1] == '\n')) ++end;
    if (end + 1 >= buf_.size()) {
        if (buf_.size() > kMaxAduAscii * 2) consume(buf_.size());
        return false;
    }
    const size_t total = end + 2;
    frame_.assign(buf_.begin(), buf_.begin() + ptrdiff_t(total));
    consume(total);

    f = Frame{};
    f.raw = frame_.data();
    f.rawLen = uint16_t(frame_.size());

    // Декодируем шестнадцатеричные пары между ':' и CR.
    pdu_.clear();
    const size_t hexLen = end - 1;
    if (hexLen < 6 || (hexLen & 1)) { f.crcOk = false; f.lenOk = false; return true; }
    for (size_t i = 1; i + 1 < end; i += 2) {
        const int hi = hexVal(frame_[i]), lo = hexVal(frame_[i + 1]);
        if (hi < 0 || lo < 0) { f.crcOk = false; f.lenOk = false; return true; }
        pdu_.push_back(uint8_t((hi << 4) | lo));
    }
    // pdu_ = addr + PDU + LRC
    const uint8_t want = lrc(pdu_.data(), pdu_.size() - 1);
    f.crcOk = (want == pdu_.back());
    f.unit  = pdu_[0];
    f.pdu   = pdu_.data() + 1;
    f.pduLen = uint16_t(pdu_.size() - 2);
    f.lenOk = f.pduLen >= 1 && f.pduLen <= kMaxPdu;
    return true;
}

bool FrameAssembler::nextTcp(Frame& f) {
    if (buf_.size() < 6) return false;
    const uint16_t len = rd16(buf_.data() + 4);
    if (len < 2 || len > kMaxPdu + 1) {
        // Заголовок повреждён — поток непригоден, отбрасываем всё.
        frame_.assign(buf_.begin(), buf_.end());
        consume(buf_.size());
        f = Frame{};
        f.raw = frame_.data(); f.rawLen = uint16_t(frame_.size());
        f.crcOk = true; f.lenOk = false;
        return true;
    }
    const size_t total = size_t(6) + len;
    if (buf_.size() < total) return false;

    frame_.assign(buf_.begin(), buf_.begin() + ptrdiff_t(total));
    consume(total);

    f = Frame{};
    f.raw = frame_.data(); f.rawLen = uint16_t(frame_.size());
    f.tid = rd16(frame_.data());
    f.pid = rd16(frame_.data() + 2);
    f.unit = frame_[6];
    f.pdu = frame_.data() + 7;
    f.pduLen = uint16_t(len - 1);
    f.crcOk = true;                       // в TCP целостность обеспечивает сам TCP
    f.lenOk = (f.pid == 0) && f.pduLen >= 1 && f.pduLen <= kMaxPdu;
    return true;
}

// ---------------------------------------------------------------------------
uint16_t buildAdu(Mode m, uint8_t unit, uint16_t tid,
                  const uint8_t* pdu, uint16_t pduLen, uint8_t* out) {
    if (pduLen < 1 || pduLen > kMaxPdu) return 0;

    switch (m) {
        case MODE_RTU: {
            out[0] = unit;
            std::memcpy(out + 1, pdu, pduLen);
            uint16_t n = uint16_t(1 + pduLen);
            crcAppend(out, n);
            return n;
        }
        case MODE_ASCII: {
            static const char* H = "0123456789ABCDEF";
            uint8_t tmp[kMaxPdu + 2];
            tmp[0] = unit;
            std::memcpy(tmp + 1, pdu, pduLen);
            const uint16_t body = uint16_t(1 + pduLen);
            tmp[body] = lrc(tmp, body);
            uint16_t n = 0;
            out[n++] = ':';
            for (uint16_t i = 0; i <= body; ++i) {
                out[n++] = uint8_t(H[tmp[i] >> 4]);
                out[n++] = uint8_t(H[tmp[i] & 0x0F]);
            }
            out[n++] = '\r';
            out[n++] = '\n';
            return n;
        }
        case MODE_TCP: {
            wr16(out, tid);
            wr16(out + 2, 0);                 // Protocol ID
            wr16(out + 4, uint16_t(pduLen + 1));
            out[6] = unit;
            std::memcpy(out + 7, pdu, pduLen);
            return uint16_t(7 + pduLen);
        }
        default:
            return 0;
    }
}

// ---------------------------------------------------------------------------
uint32_t charTimeMicros(uint32_t baud, int bitsPerChar, uint32_t n) {
    if (baud == 0) baud = 9600;
    if (bitsPerChar <= 0) bitsPerChar = 11;
    return uint32_t((uint64_t(n) * uint32_t(bitsPerChar) * 1000000ull) / baud);
}

uint32_t t35Micros(uint32_t baud, int bitsPerChar) {
    // Стандарт: для скоростей выше 19200 бод пауза фиксирована 1750 мкс.
    if (baud > 19200) return 1750;
    return charTimeMicros(baud, bitsPerChar, 35) / 10;
}

uint32_t t15Micros(uint32_t baud, int bitsPerChar) {
    if (baud > 19200) return 750;
    return charTimeMicros(baud, bitsPerChar, 15) / 10;
}

}  // namespace mb
