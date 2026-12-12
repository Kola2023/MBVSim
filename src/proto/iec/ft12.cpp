#include "ft12.h"

#include <cstdio>
#include <cstring>

namespace mb {
namespace iec {

const char* ft12FuncName(uint8_t ctrl) {
    const uint8_t f = uint8_t(ctrl & FT_FUNC);
    if (ctrl & FT_PRM) {
        switch (f) {
            case PF_RESET_LINK:       return "сброс канала";
            case PF_RESET_USER:       return "сброс процесса";
            case PF_TEST_LINK:        return "проверка канала";
            case PF_USER_DATA_CONF:   return "данные (с подтверждением)";
            case PF_USER_DATA_NOCONF: return "данные (без подтверждения)";
            case PF_REQ_ACCESS:       return "запрос доступа";
            case PF_REQ_STATUS:       return "запрос состояния канала";
            case PF_REQ_CLASS1:       return "запрос класса 1";
            case PF_REQ_CLASS2:       return "запрос класса 2";
            default:                  return "функция не описана";
        }
    }
    switch (f) {
        case SF_ACK:          return "подтверждение";
        case SF_NACK:         return "отказ: занято";
        case SF_USER_DATA:    return "данные";
        case SF_NO_DATA:      return "данных нет";
        case SF_STATUS:       return "состояние канала";
        case SF_LINK_BUSY:    return "служба канала не работает";
        case SF_LINK_NO_FUNC: return "служба канала не реализована";
        default:              return "функция не описана";
    }
}

uint8_t ft12CtrlPrimary(uint8_t func, bool fcb, bool fcv) {
    return uint8_t(FT_PRM | (fcb ? FT_FCB : 0) | (fcv ? FT_FCV : 0) | (func & FT_FUNC));
}

uint8_t ft12CtrlSecondary(uint8_t func, bool acd, bool dfc) {
    return uint8_t((acd ? FT_ACD : 0) | (dfc ? FT_DFC : 0) | (func & FT_FUNC));
}

// Контрольная сумма — арифметическая, по модулю 256, по тем же октетам, что
// посчитаны в поле длины: управление, адрес и ASDU.
static uint8_t ft12Sum(const uint8_t* p, size_t n) {
    unsigned s = 0;
    for (size_t i = 0; i < n; ++i) s += p[i];
    return uint8_t(s & 0xFF);
}

int ft12BuildSingle(uint8_t* out, size_t cap) {
    if (cap < 1) return -1;
    out[0] = kFt12SingleAck;
    return 1;
}

int ft12BuildFixed(uint8_t ctrl, uint16_t addr, int addrSize, uint8_t* out, size_t cap) {
    if (addrSize < 0 || addrSize > 2) return -1;
    const size_t total = size_t(4 + addrSize);   // 10 C [A..] CS 16
    if (cap < total) return -1;
    out[0] = kFt12StartFixed;
    out[1] = ctrl;
    if (addrSize >= 1) out[2] = uint8_t(addr & 0xFF);
    if (addrSize == 2) out[3] = uint8_t(addr >> 8);
    out[2 + addrSize] = ft12Sum(out + 1, size_t(1 + addrSize));
    out[3 + addrSize] = kFt12End;
    return int(total);
}

int ft12BuildVariable(uint8_t ctrl, uint16_t addr, int addrSize,
                      const uint8_t* asdu, size_t asduLen, uint8_t* out, size_t cap) {
    if (addrSize < 0 || addrSize > 2 || !asdu || asduLen == 0) return -1;
    const size_t user = size_t(1 + addrSize) + asduLen;   // C + A + ASDU
    if (user > 255) return -1;
    const size_t total = user + 6;                        // 68 L L 68 … CS 16
    if (cap < total) return -1;

    out[0] = kFt12StartVariable;
    out[1] = uint8_t(user);
    out[2] = uint8_t(user);      // длина передаётся дважды — так её и проверяют
    out[3] = kFt12StartVariable;
    out[4] = ctrl;
    if (addrSize >= 1) out[5] = uint8_t(addr & 0xFF);
    if (addrSize == 2) out[6] = uint8_t(addr >> 8);
    std::memcpy(out + 5 + addrSize, asdu, asduLen);
    out[4 + user] = ft12Sum(out + 4, user);
    out[5 + user] = kFt12End;
    return int(total);
}

// ------------------------------------------------------------- Разбор -------
void Ft12Assembler::push(const uint8_t* p, size_t n) {
    if (n) buf_.insert(buf_.end(), p, p + n);
}

bool Ft12Assembler::next(Ft12Frame& out, std::string& note) {
    note.clear();
    if (cut_) {
        buf_.erase(buf_.begin(), buf_.begin() + ptrdiff_t(cut_));
        cut_ = 0;
    }

    size_t dropped = 0;
    for (;;) {
        // Выбрасываем всё до похожего на начало кадра. На линии это норма:
        // мусор появляется от включения прибора и от неверной скорости.
        while (!buf_.empty() && buf_[0] != kFt12StartFixed &&
               buf_[0] != kFt12StartVariable && buf_[0] != kFt12SingleAck) {
            buf_.erase(buf_.begin());
            ++dropped;
        }
        if (dropped) {
            char b[96];
            std::snprintf(b, sizeof(b), "Пропущено байт до начала кадра: %u",
                          unsigned(dropped));
            note = b;
            dropped = 0;
        }
        if (buf_.empty()) return false;

        if (buf_[0] == kFt12SingleAck) {
            out = Ft12Frame{};
            out.kind = Ft12Frame::K_SINGLE;
            cut_ = 1;
            return true;
        }

        if (buf_[0] == kFt12StartFixed) {
            const size_t total = size_t(4 + addrSize_);
            if (buf_.size() < total) return false;
            const uint8_t cs = ft12Sum(buf_.data() + 1, size_t(1 + addrSize_));
            if (buf_[2 + addrSize_] != cs || buf_[3 + addrSize_] != kFt12End) {
                // Не наш кадр: либо сумма не сошлась, либо конец не на месте.
                // Сдвигаемся на байт и ищем дальше — синхронизацию на линии
                // восстанавливают именно так.
                note = "Кадр постоянной длины: не сошлась контрольная сумма";
                buf_.erase(buf_.begin());
                continue;
            }
            out = Ft12Frame{};
            out.kind    = Ft12Frame::K_FIXED;
            out.ctrl    = buf_[1];
            out.prm     = (out.ctrl & FT_PRM) != 0;
            out.func    = uint8_t(out.ctrl & FT_FUNC);
            out.fcb     = out.prm && (out.ctrl & FT_FCB);
            out.fcv     = out.prm && (out.ctrl & FT_FCV);
            out.acd     = !out.prm && (out.ctrl & FT_ACD);
            out.dfc     = !out.prm && (out.ctrl & FT_DFC);
            if (addrSize_ >= 1) out.address = buf_[2];
            if (addrSize_ == 2) out.address = uint16_t(buf_[2] | (uint16_t(buf_[3]) << 8));
            cut_ = total;
            return true;
        }

        // Переменная длина.
        if (buf_.size() < 4) return false;
        const size_t user = buf_[1];
        if (buf_[2] != buf_[1] || buf_[3] != kFt12StartVariable ||
            user < size_t(1 + addrSize_)) {
            note = "Кадр переменной длины: длина не подтвердилась";
            buf_.erase(buf_.begin());
            continue;
        }
        const size_t total = user + 6;
        if (buf_.size() < total) return false;
        const uint8_t cs = ft12Sum(buf_.data() + 4, user);
        if (buf_[4 + user] != cs || buf_[5 + user] != kFt12End) {
            note = "Кадр переменной длины: не сошлась контрольная сумма";
            buf_.erase(buf_.begin());
            continue;
        }

        out = Ft12Frame{};
        out.kind = Ft12Frame::K_VARIABLE;
        out.ctrl = buf_[4];
        out.prm  = (out.ctrl & FT_PRM) != 0;
        out.func = uint8_t(out.ctrl & FT_FUNC);
        out.fcb  = out.prm && (out.ctrl & FT_FCB);
        out.fcv  = out.prm && (out.ctrl & FT_FCV);
        out.acd  = !out.prm && (out.ctrl & FT_ACD);
        out.dfc  = !out.prm && (out.ctrl & FT_DFC);
        if (addrSize_ >= 1) out.address = buf_[5];
        if (addrSize_ == 2) out.address = uint16_t(buf_[5] | (uint16_t(buf_[6]) << 8));
        out.asdu    = buf_.data() + 5 + addrSize_;
        out.asduLen = user - size_t(1 + addrSize_);
        cut_ = total;
        return true;
    }
}

std::string ft12Describe(const Ft12Frame& f) {
    char b[192];
    if (f.kind == Ft12Frame::K_SINGLE) return "E5 — подтверждение";

    const char* who = f.prm ? "первичная" : "вторичная";
    std::string s;
    std::snprintf(b, sizeof(b), "%s: %s", who, ft12FuncName(f.ctrl));
    s = b;
    if (f.prm && f.fcv) { s += f.fcb ? ", FCB=1" : ", FCB=0"; }
    if (!f.prm && f.acd) s += ", есть класс 1";
    if (!f.prm && f.dfc) s += ", приём переполнен";
    std::snprintf(b, sizeof(b), ", адрес %u", unsigned(f.address));
    s += b;
    return s;
}

}  // namespace iec
}  // namespace mb
