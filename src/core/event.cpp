#include "event.h"

#include <cstring>

namespace mb {

const char* eventKindName(EventKind k) {
    switch (k) {
        case EV_VALUE:   return "значение";
        case EV_QUALITY: return "качество";
        case EV_LINK:    return "линия";
        default:         return "?";
    }
}

const char* exchangeModeName(ExchangeMode m) {
    switch (m) {
        case XM_POLL:          return "циклически";
        case XM_SPONTANEOUS:   return "спонтанно";
        case XM_INTERROGATION: return "однократно";
        default:               return "?";
    }
}

// Обрезка по границе символа UTF-8: пояснения бывают длиннее поля, а резать
// по байтам нельзя — в мониторе от этого появлялся мусорный знак.
void Event::setNote(const char* s) {
    if (!s) { note[0] = 0; return; }
    const size_t cap = sizeof(note);
    size_t n = 0;
    while (s[n] && n + 1 < cap) ++n;
    if (s[n]) {
        while (n > 0 && (uint8_t(s[n]) & 0xC0) == 0x80) --n;
    }
    std::memcpy(note, s, n);
    note[n] = 0;
}

// ---------------------------------------------------------------- EventLog --
void EventLog::setCapacity(size_t n) {
    if (n < 64) n = 64;
    std::lock_guard g(mtx_);
    buf_.assign(n, Event{});
    cap_   = n;
    head_  = 0;
    count_ = 0;
}

size_t EventLog::capacity() const {
    std::lock_guard g(mtx_);
    return cap_;
}

void EventLog::setEnabled(bool on) {
    std::lock_guard g(mtx_);
    on_ = on;
}

bool EventLog::enabled() const {
    std::lock_guard g(mtx_);
    return on_;
}

void EventLog::push(const Event& e) {
    std::lock_guard g(mtx_);
    if (!on_ || !cap_) return;

    Event& slot = buf_[head_];
    slot = e;
    slot.seq = ++seq_;

    head_ = (head_ + 1) % cap_;
    if (count_ < cap_) ++count_;
    else               ++dropped_;   // кольцо полное: самое старое вытеснено
}

size_t EventLog::size() const {
    std::lock_guard g(mtx_);
    return count_;
}

uint64_t EventLog::lastSeq() const {
    std::lock_guard g(mtx_);
    return seq_;
}

uint64_t EventLog::firstSeq() const {
    std::lock_guard g(mtx_);
    return count_ ? (seq_ - count_ + 1) : 0;
}

uint64_t EventLog::dropped() const {
    std::lock_guard g(mtx_);
    return dropped_;
}

bool EventLog::at(size_t index, Event& out) const {
    std::lock_guard g(mtx_);
    if (index >= count_) return false;
    const size_t start = (head_ + cap_ - count_) % cap_;
    out = buf_[(start + index) % cap_];
    return true;
}

bool EventLog::readAfter(uint64_t afterSeq, std::vector<Event>& out, size_t max) const {
    out.clear();
    std::lock_guard g(mtx_);
    if (!count_) return true;                       // ничего нового — это не разрыв

    const uint64_t first = seq_ - count_ + 1;
    // Нужное событие уже вытеснено: догонять нечего, нужен полный срез.
    if (afterSeq + 1 < first) return false;
    if (afterSeq >= seq_) return true;              // получатель и так в курсе

    const size_t start = (head_ + cap_ - count_) % cap_;
    const size_t skip  = size_t(afterSeq + 1 - first);
    size_t n = count_ - skip;
    if (max && n > max) n = max;

    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(buf_[(start + skip + i) % cap_]);
    return true;
}

void EventLog::clear() {
    std::lock_guard g(mtx_);
    head_ = 0;
    count_ = 0;
    // seq_ и dropped_ намеренно не сбрасываются: получатели помнят свои
    // номера, и обнуление счётчика выглядело бы для них как возврат в прошлое.
}

}  // namespace mb
