#include "tag.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mb {

// ============================================================== Названия ====
const char* dataTypeName(DataType t) {
    switch (t) {
        case DT_NONE:   return "—";
        case DT_BOOL:   return "Бит";
        case DT_INT16:  return "Int16";
        case DT_UINT16: return "UInt16";
        case DT_INT32:  return "Int32";
        case DT_UINT32: return "UInt32";
        case DT_INT64:  return "Int64";
        case DT_UINT64: return "UInt64";
        case DT_FLOAT:  return "Float";
        case DT_DOUBLE: return "Double";
        case DT_STRING: return "Строка";
        case DT_BYTES:  return "Байты";
        default:        return "?";
    }
}

bool dataTypeIsNumber(DataType t) {
    return t >= DT_BOOL && t <= DT_DOUBLE;
}

const char* qualityName(TagQuality q) {
    if (q.q == Q_GOOD) return "хорошее";
    switch (q.reason) {
        case QR_NEVER_READ:     return "нет данных";
        case QR_NOT_CONNECTED:  return "нет связи";
        case QR_TIMEOUT:        return "нет ответа";
        case QR_PROTOCOL_ERROR: return "отказ устройства";
        case QR_BAD_FRAME:      return "испорченный кадр";
        case QR_STALE:          return "устарело";
        case QR_SUBSTITUTED:    return "задано вручную";
        case QR_DEVICE_FLAG:    return "недостоверно (устройство)";
        default:                return q.q == Q_BAD ? "плохое" : "сомнительное";
    }
}

const char* timeSourceName(TimeSource s) {
    return s == TS_DEVICE ? "устройство" : "программа";
}

// =============================================================== Variant ====
Variant Variant::ofBool(bool v) {
    Variant x;
    x.type_ = DT_BOOL;
    x.u_ = v ? 1u : 0u;
    return x;
}

Variant Variant::ofI64(int64_t v, DataType t) {
    Variant x;
    x.type_ = t;
    x.i_ = v;
    return x;
}

Variant Variant::ofU64(uint64_t v, DataType t) {
    Variant x;
    x.type_ = t;
    x.u_ = v;
    return x;
}

Variant Variant::ofDouble(double v, DataType t) {
    Variant x;
    x.type_ = t;
    x.d_ = v;
    return x;
}

Variant Variant::ofString(const std::string& v) {
    Variant x;
    x.type_ = DT_STRING;
    x.blob_ = v;
    return x;
}

Variant Variant::ofBytes(const uint8_t* p, size_t n) {
    Variant x;
    x.type_ = DT_BYTES;
    if (p && n) x.blob_.assign(reinterpret_cast<const char*>(p), n);
    return x;
}

// Знаковые и беззнаковые типы хранятся в одном объединении, поэтому перевод
// между ними — это выбор поля, а не преобразование числа.
bool Variant::toBool() const {
    switch (type_) {
        case DT_NONE:   return false;
        case DT_FLOAT:
        case DT_DOUBLE: return d_ != 0.0;
        case DT_STRING:
        case DT_BYTES:  return !blob_.empty();
        default:        return u_ != 0;
    }
}

int64_t Variant::toI64() const {
    switch (type_) {
        case DT_NONE:   return 0;
        case DT_FLOAT:
        case DT_DOUBLE: return int64_t(d_);
        case DT_STRING:
        case DT_BYTES:  return 0;
        default:        return i_;
    }
}

uint64_t Variant::toU64() const {
    switch (type_) {
        case DT_NONE:   return 0;
        case DT_FLOAT:
        case DT_DOUBLE: return uint64_t(d_ < 0 ? 0 : d_);
        case DT_STRING:
        case DT_BYTES:  return 0;
        default:        return u_;
    }
}

double Variant::toDouble() const {
    switch (type_) {
        case DT_NONE:   return 0.0;
        case DT_FLOAT:
        case DT_DOUBLE: return d_;
        case DT_INT16:
        case DT_INT32:
        case DT_INT64:  return double(i_);
        case DT_STRING:
        case DT_BYTES:  return 0.0;
        default:        return double(u_);
    }
}

std::string Variant::text() const {
    char b[64];
    switch (type_) {
        case DT_NONE:
            return "";
        case DT_BOOL:
            return u_ ? "1" : "0";
        case DT_INT16: case DT_INT32: case DT_INT64:
            std::snprintf(b, sizeof(b), "%lld", (long long)i_);
            return b;
        case DT_UINT16: case DT_UINT32: case DT_UINT64:
            std::snprintf(b, sizeof(b), "%llu", (unsigned long long)u_);
            return b;
        case DT_FLOAT:
            std::snprintf(b, sizeof(b), "%.6g", d_);
            return b;
        case DT_DOUBLE:
            std::snprintf(b, sizeof(b), "%.10g", d_);
            return b;
        case DT_STRING:
            return blob_;
        case DT_BYTES: {
            std::string s;
            s.reserve(blob_.size() * 3);
            for (size_t i = 0; i < blob_.size(); ++i) {
                std::snprintf(b, sizeof(b), "%02X", uint8_t(blob_[i]));
                if (i) s += ' ';
                s += b;
            }
            return s;
        }
        default:
            return "";
    }
}

bool Variant::operator==(const Variant& o) const {
    if (type_ != o.type_) return false;
    switch (type_) {
        case DT_NONE:   return true;
        case DT_FLOAT:
        case DT_DOUBLE: return d_ == o.d_;
        case DT_STRING:
        case DT_BYTES:  return blob_ == o.blob_;
        default:        return u_ == o.u_;
    }
}

// ============================================================== TagStore ====
size_t TagStore::lowerBound(uint64_t key) const {
    size_t lo = 0, hi = items_.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (items_[mid].key < key) lo = mid + 1;
        else                       hi = mid;
    }
    return lo;
}

const TagValue* TagStore::find(Table t, uint32_t addr) const {
    const uint64_t k = makeKey(t, addr);
    const size_t i = lowerBound(k);
    if (i < items_.size() && items_[i].key == k) return &items_[i].value;
    return nullptr;
}

TagValue& TagStore::touch(Table t, uint32_t addr) {
    const uint64_t k = makeKey(t, addr);
    const size_t i = lowerBound(k);
    if (i < items_.size() && items_[i].key == k) return items_[i].value;
    Item it;
    it.key = k;
    return items_.insert(items_.begin() + ptrdiff_t(i), it)->value;
}

void TagStore::set(Table t, uint32_t addr, const TagValue& v) {
    touch(t, addr) = v;
}

void TagStore::stamp(Table t, uint32_t addr, TagQuality q, uint64_t timeUs, TimeSource src) {
    TagValue& v = touch(t, addr);
    v.quality    = q;
    v.timeUs     = timeUs;
    v.timeSource = src;
}

// Диапазон проставляется одним проходом: для Modbus это типичный случай
// (запись 125 регистров подряд), и вставлять их по одному значило бы двигать
// хвост вектора столько же раз.
void TagStore::stampRange(Table t, uint32_t addr, uint32_t count,
                          TagQuality q, uint64_t timeUs, TimeSource src) {
    if (!count) return;

    const uint64_t kFirst = makeKey(t, addr);
    const uint64_t kLast  = makeKey(t, addr + count - 1);
    const size_t   from   = lowerBound(kFirst);
    size_t         to     = from;
    while (to < items_.size() && items_[to].key <= kLast) ++to;

    const size_t present = to - from;
    if (present < count) {
        // Точек в диапазоне меньше, чем нужно: раздвигаем вектор один раз и
        // перекладываем существующие значения на свои места.
        std::vector<Item> merged;
        merged.reserve(count);
        size_t k = from;
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t key = kFirst + i;
            Item it;
            it.key = key;
            if (k < to && items_[k].key == key) it.value = items_[k++].value;
            merged.push_back(it);
        }
        items_.erase(items_.begin() + ptrdiff_t(from), items_.begin() + ptrdiff_t(to));
        items_.insert(items_.begin() + ptrdiff_t(from), merged.begin(), merged.end());
        to = from + count;
    }

    for (size_t i = from; i < to; ++i) {
        items_[i].value.quality    = q;
        items_[i].value.timeUs     = timeUs;
        items_[i].value.timeSource = src;
    }
}

void TagStore::erase(Table t, uint32_t addr) {
    const uint64_t k = makeKey(t, addr);
    const size_t i = lowerBound(k);
    if (i < items_.size() && items_[i].key == k)
        items_.erase(items_.begin() + ptrdiff_t(i));
}

void TagStore::eraseRange(Table t, uint32_t addr, uint32_t count) {
    if (!count) return;
    const uint64_t kFirst = makeKey(t, addr);
    const uint64_t kLast  = makeKey(t, addr + count - 1);
    const size_t   from   = lowerBound(kFirst);
    size_t         to     = from;
    while (to < items_.size() && items_[to].key <= kLast) ++to;
    if (to > from) items_.erase(items_.begin() + ptrdiff_t(from), items_.begin() + ptrdiff_t(to));
}

}  // namespace mb
