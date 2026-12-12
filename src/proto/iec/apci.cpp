#include "apci.h"

#include <cstdio>
#include <cstring>

namespace mb {
namespace iec {

const char* ufuncName(uint8_t f) {
    switch (f) {
        case U_STARTDT_ACT: return "STARTDT act";
        case U_STARTDT_CON: return "STARTDT con";
        case U_STOPDT_ACT:  return "STOPDT act";
        case U_STOPDT_CON:  return "STOPDT con";
        case U_TESTFR_ACT:  return "TESTFR act";
        case U_TESTFR_CON:  return "TESTFR con";
        default:            return "U-кадр не опознан";
    }
}

// --------------------------------------------------------------- Сборка -----
int buildI(uint16_t sendSeq, uint16_t recvSeq, const uint8_t* asdu, size_t asduLen,
           uint8_t* out, size_t cap) {
    const size_t total = 6 + asduLen;
    if (total > kMaxApdu || total > cap || asduLen == 0) return -1;
    out[0] = kStartByte;
    out[1] = uint8_t(4 + asduLen);
    // Младший бит первого байта управления у I-кадра всегда 0 — по нему формат
    // и отличают. Счётчик 15-битный и лежит сдвинутым на бит влево.
    out[2] = uint8_t((sendSeq << 1) & 0xFE);
    out[3] = uint8_t((sendSeq >> 7) & 0xFF);
    out[4] = uint8_t((recvSeq << 1) & 0xFE);
    out[5] = uint8_t((recvSeq >> 7) & 0xFF);
    std::memcpy(out + 6, asdu, asduLen);
    return int(total);
}

int buildS(uint16_t recvSeq, uint8_t* out, size_t cap) {
    if (cap < 6) return -1;
    out[0] = kStartByte;
    out[1] = 4;
    out[2] = 0x01;          // признак S-кадра
    out[3] = 0x00;
    out[4] = uint8_t((recvSeq << 1) & 0xFE);
    out[5] = uint8_t((recvSeq >> 7) & 0xFF);
    return 6;
}

int buildU(uint8_t func, uint8_t* out, size_t cap) {
    if (cap < 6) return -1;
    out[0] = kStartByte;
    out[1] = 4;
    out[2] = uint8_t(func | 0x03);   // два младших бита — признак U-кадра
    out[3] = 0x00;
    out[4] = 0x00;
    out[5] = 0x00;
    return 6;
}

// --------------------------------------------------------------- Разбор -----
void ApduAssembler::push(const uint8_t* p, size_t n) {
    if (n) buf_.insert(buf_.end(), p, p + n);
}

bool ApduAssembler::next(Apdu& out, bool& broken) {
    broken = false;
    if (pendingCut_) {
        buf_.erase(buf_.begin(), buf_.begin() + ptrdiff_t(pendingCut_));
        pendingCut_ = 0;
    }
    for (;;) {
        if (buf_.size() < 2) return false;

        if (buf_[0] != kStartByte) {
            // Чужой байт в начале кадра. Искать 0x68 дальше по потоку — плохая
            // мысль: длина считается от начала, и «найденный» старт почти
            // наверняка окажется байтом данных. Связь рвём.
            broken = true;
            return false;
        }
        const size_t len = buf_[1];
        if (len < 4 || len > kMaxApduLen) { broken = true; return false; }
        if (buf_.size() < len + 2) return false;   // кадр ещё не весь пришёл

        const uint8_t* c = buf_.data() + 2;
        out = Apdu{};
        if ((c[0] & 0x01) == 0) {
            out.format  = AP_I;
            out.sendSeq = uint16_t((c[0] >> 1) | (uint16_t(c[1]) << 7));
            out.recvSeq = uint16_t((c[2] >> 1) | (uint16_t(c[3]) << 7));
            out.asdu    = buf_.data() + 6;
            out.asduLen = len - 4;
            if (out.asduLen == 0) { broken = true; return false; }   // I без ASDU не бывает
        } else if ((c[0] & 0x03) == 0x01) {
            out.format  = AP_S;
            out.recvSeq = uint16_t((c[2] >> 1) | (uint16_t(c[3]) << 7));
            if (len != 4) { broken = true; return false; }
        } else {
            out.format = AP_U;
            out.ufunc  = uint8_t(c[0] & 0xFC);
            if (len != 4) { broken = true; return false; }
        }

        // Кадр отдан наружу указателем внутрь буфера — значит, вырезать его
        // можно только на следующем вызове. Поэтому отдаём сейчас, а буфер
        // подрезаем в начале следующего захода.
        pendingCut_ = len + 2;
        return true;
    }
}

std::string describeApci(const Apdu& a) {
    char b[96];
    switch (a.format) {
        case AP_I:
            std::snprintf(b, sizeof(b), "I N(S)=%u N(R)=%u", unsigned(a.sendSeq),
                          unsigned(a.recvSeq));
            return b;
        case AP_S:
            std::snprintf(b, sizeof(b), "S N(R)=%u", unsigned(a.recvSeq));
            return b;
        default:
            std::snprintf(b, sizeof(b), "U %s", ufuncName(a.ufunc));
            return b;
    }
}

std::string T104Params::check() const {
    if (k < 1 || k > 32767) return "k — от 1 до 32767";
    if (w < 1 || w > k)     return "w должно быть от 1 до k";
    // Стандарт советует w ≈ 2/3 k и прямо требует t2 < t1.
    if (t1 < 1 || t1 > 255) return "t1 — от 1 до 255 с";
    if (t2 < 1 || t2 >= t1) return "t2 должно быть меньше t1";
    if (t3 < 1)             return "t3 — не меньше секунды";
    if (t0 < 1 || t0 > 255) return "t0 — от 1 до 255 с";
    return "";
}

}  // namespace iec
}  // namespace mb
