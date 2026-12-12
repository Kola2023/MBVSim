#include "modbus.h"

#include "iec101.h"
#include "mbusproto.h"
#include "bacnetproto.h"
#include "eipproto.h"
#include "iec104.h"

#include "../core/crc.h"
#include "../core/pdu.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace mb {

// Генератор псевдослучайных чисел инжектора отказов. Он общий на канал, потому
// что «10 % потерянных ответов» должны считаться от всего обмена, а не от
// каждого соединения по отдельности.
uint32_t ModbusSession::rnd() {
    std::lock_guard g(ctx_.shared.rngMtx);
    uint32_t& s = ctx_.shared.rng;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}

// Слой протокола ведёт разговор; роль задаётся настройками канала.
void ModbusSession::run(IChannel& ch) {
    noteLinkEvent(true, "Линия открыта");
    if (ctx_.cfg.role == ROLE_SLAVE) {
        // Режим Listen Only, в который устройство перевёл мастер, не переживает
        // перезапуска линии — как у прибора он не переживает включения питания.
        std::lock_guard g(ctx_.proj.cfgMtx);
        for (SlaveDevice* d : ctx_.proj.devicesForLink(ctx_.cfg.id)) {
            std::lock_guard dg(d->mtx);
            d->listenOnlyForced = false;
        }
    }
    if (ctx_.cfg.role == ROLE_SLAVE) slaveLoop(ch);
    else                             masterLoop(ch);
    noteLinkClosed(ch);
}

// Почему разговор кончился — одной строкой. Раньше об этом не писалось вовсе:
// сессия молча выходила, канал так же молча открывался заново, и со стороны
// разрыв связи был неотличим от «просто нет ответа». Теперь причина попадает и
// в монитор обмена, и в журнал событий — там, где её будут искать.
std::string ModbusSession::closeReason(IChannel& s) const {
    if (stop()) return "Линия закрыта: остановка канала";
    if (!s.alive()) {
        std::string why = "Связь потеряна";
        const char* p = s.peer();
        if (p && p[0]) { why += " ("; why += p; why += ")"; }
        const char* e = s.lastError();
        if (e && e[0]) { why += ": "; why += e; }
        return why;
    }
    return "Линия закрыта";
}

void ModbusSession::noteLinkClosed(IChannel& s) {
    const bool lost = !stop() && !s.alive();
    const std::string why = closeReason(s);
    ctx_.log.addNote(ctx_.cfg.id, lost ? DIR_ERR : DIR_INFO, why.c_str(),
                     uint16_t(lost ? TF_LINK_ERROR : 0));
    noteLinkEvent(false, why.c_str());
}

// ============================================================ Сессия slave ===
// Канал сообщений (Modbus Plus): границы кадра задаёт драйвер, обрамления нет.
// Сборщик кадров здесь не просто лишний, он вреден — он ждал бы контрольную
// сумму, которой в сообщении нет, и не отдал бы ни одного кадра.
void ModbusSession::slaveMessageLoop(IChannel& s) {
    uint8_t buf[kMaxPdu];
    while (!stop() && s.alive()) {
        const int n = s.read(buf, int(sizeof(buf)), 500);
        if (n == CH_CANCEL) break;
        if (n == CH_ERROR) {
            if (s.errorIsFatal()) break;
            ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
            sleepMs(100);
            continue;
        }
        if (n <= 0) continue;

        Frame f;
        f.unit   = s.unitHint();
        f.pdu    = buf;
        f.pduLen = uint16_t(n);
        f.raw    = buf;
        f.rawLen = uint16_t(n);
        f.crcOk  = true;   // целость сообщения обеспечил драйвер
        f.lenOk  = true;
        handleFrame(s, f);
    }
}

void ModbusSession::slaveLoop(IChannel& s) {
    if (!s.caps().stream) { slaveMessageLoop(s); return; }

    FrameAssembler fa;
    fa.configure(ctx_.cfg.mode, ROLE_SLAVE);

    uint8_t buf[1024];
    int errStreak = 0;
    const int kMaxErrStreak = 20;   // ~2 с непрерывных ошибок — тогда переоткрываем порт

    while (!stop() && s.alive()) {
        const int n = s.read(buf, int(sizeof(buf)), 100);
        if (n == CH_CANCEL) break;        // отмена
        if (n == CH_ERROR) {
            if (s.errorIsFatal()) break;              // сокет закрыт
            if (++errStreak == 1) {
                char b[160];
                std::snprintf(b, sizeof(b), "Сбой чтения порта: %s", s.lastError());
                ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, b, TF_TIMEOUT);
            }
            ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
            if (errStreak >= kMaxErrStreak) break;    // порт действительно потерян
            sleepMs(100);
            continue;
        }
        errStreak = 0;
        if (n <= 0) {                     // тайм-аут — на линии пауза
            fa.onGap();
        } else {
            fa.push(buf, size_t(n));
            if (s.idleAfterRead() || ctx_.cfg.mode != MODE_RTU) fa.onGap();
        }

        Frame f;
        while (fa.next(f)) {
            if (stop()) return;
            handleFrame(s, f);
        }
    }
}

void ModbusSession::handleFrame(IChannel& s, const Frame& f) {
    // На канале сообщений обрамления нет: адрес, контрольную сумму и заголовок
    // добавляет и снимает сам драйвер среды. Монитору об этом надо сказать,
    // иначе он станет искать адресный байт там, где сразу код функции.
    const bool raw = !s.caps().stream;

    uint16_t rxFlags = raw ? TF_RAW_PDU : 0;
    if (!f.crcOk) rxFlags |= TF_CRC_ERROR;
    if (!f.lenOk) rxFlags |= TF_LEN_ERROR;

    ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);

    const uint8_t fcByte = (f.pdu && f.pduLen) ? f.pdu[0] : 0;
    ctx_.log.add(ctx_.cfg.id, DIR_RX, ctx_.cfg.mode, ROLE_SLAVE, f.raw, f.rawLen, rxFlags, f.unit, fcByte, 0);

    if (!f.crcOk) {
        ctx_.stats.errCrc.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard g(ctx_.proj.cfgMtx);
        for (SlaveDevice* d : ctx_.proj.devicesForLink(ctx_.cfg.id)) {
            std::lock_guard dg(d->mtx);
            ++d->counters.busCommErr;
            ++d->errFrames;
        }
        return;
    }
    if (!f.lenOk || !f.pdu || f.pduLen < 1) {
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    bool broadcast = (f.unit == 0);
    uint8_t aduOut[kMaxAduAscii];

    std::unique_lock cfgLock(ctx_.proj.cfgMtx);

    // Modbus TCP: адреса 0 и 255 — обращение к самому прибору, а не к линии за
    // ним. Широковещания в TCP нет, и мастера, которым адрес не важен, ставят
    // именно 255 (так велит руководство по реализации Modbus TCP) или 0. Если
    // устройства с таким Unit ID в проекте нет, а на канале оно одно, отвечает
    // оно — иначе такой мастер получал бы одни тайм-ауты. Когда устройств
    // несколько, угадывать не берёмся: адрес обязан быть точным.
    SlaveDevice* direct = nullptr;
    if (ctx_.cfg.mode == MODE_TCP && !raw && (f.unit == 0 || f.unit == 0xFF)) {
        direct = ctx_.proj.deviceFor(ctx_.cfg.id, f.unit);
        if (!direct) {
            SlaveDevice* only = nullptr;
            int n = 0;
            for (SlaveDevice* d : ctx_.proj.devicesForLink(ctx_.cfg.id))
                if (d->enabled) { only = d; ++n; }
            if (n == 1) direct = only;
        }
        if (direct) broadcast = false;
    }

    if (broadcast) {
        // Широковещательный запрос выполняют все устройства канала, ответа нет.
        for (SlaveDevice* d : ctx_.proj.devicesForLink(ctx_.cfg.id)) {
            if (!d->allowBroadcast) continue;
            std::lock_guard dg(d->mtx);
            d->lastActivityMs = nowMillis();
            slaveProcess(*d, f.pdu, f.pduLen, true);
        }
        ctx_.log.addNote(ctx_.cfg.id, DIR_INFO, "Широковещательный запрос — ответа нет", TF_BROADCAST);
        return;
    }

    SlaveDevice* dev = direct ? direct : ctx_.proj.deviceFor(ctx_.cfg.id, f.unit);
    if (!dev) {
        ctx_.stats.ignored.fetch_add(1, std::memory_order_relaxed);
        char b[64];
        std::snprintf(b, sizeof(b), "Unit ID %u не обслуживается", unsigned(f.unit));
        ctx_.log.addNote(ctx_.cfg.id, DIR_INFO, b, TF_IGNORED);
        return;
    }

    SlaveResult res;
    FaultConfig fault;
    // Запись мастера — событие по своей природе: она приходит, когда захочет
    // мастер, а не когда мы спросили. Что именно записано, берём из кольца
    // отметок устройства, чтобы не разбирать кадр второй раз.
    bool      wrote = false;
    WriteMark mark{};
    uint16_t  markValue = 0;
    {
        std::lock_guard dg(dev->mtx);
        dev->lastActivityMs = nowMillis();
        fault = dev->fault;
        const uint64_t marksBefore = dev->writeMarks.seq();
        res = slaveProcess(*dev, f.pdu, f.pduLen, false);
        if (dev->writeMarks.seq() != marksBefore) {
            if (const WriteMark* m = dev->writeMarks.newest()) {
                mark  = *m;
                wrote = true;
                if (mark.count == 1) {
                    markValue = SlaveDevice::isBitTable(mark.table)
                                    ? uint16_t(dev->bits(mark.table).get(uint16_t(mark.addr)) ? 1 : 0)
                                    : dev->regs(mark.table).get(uint16_t(mark.addr));
                }
            }
        }
    }
    const int devId = dev->id;
    cfgLock.unlock();

    if (wrote) noteMasterWriteEvent(devId, mark, markValue);

    if (!res.respond) {
        ctx_.log.addNote(ctx_.cfg.id, DIR_INFO, "Ответ подавлен устройством");
        return;
    }

    // --- Инжектор отказов: потеря ответа
    if (fault.enabled && fault.dropPercent > 0 &&
        (rnd() % 100u) < fault.dropPercent) {
        ctx_.stats.errTimeout.fetch_add(1, std::memory_order_relaxed);
        ctx_.log.addNote(ctx_.cfg.id, DIR_INFO, "Ответ намеренно не отправлен (инжектор)", TF_INJECTED);
        return;
    }

    // --- Инжектор отказов: задержка ответа
    if (fault.enabled && (fault.responseDelayMs || fault.jitterMs)) {
        uint32_t d = fault.responseDelayMs;
        if (fault.jitterMs) d += rnd() % (fault.jitterMs + 1);
        sleepMs(d);
        if (stop()) return;
    }

    // На канале сообщений обрамление не нужно: драйвер соберёт кадр сам.
    uint16_t aduLen = 0;
    if (raw) {
        aduLen = res.pdu.len;
        if (aduLen > sizeof(aduOut)) return;
        std::memcpy(aduOut, res.pdu.data, aduLen);
    } else {
        aduLen = buildAdu(ctx_.cfg.mode, f.unit, f.tid, res.pdu.data, res.pdu.len, aduOut);
    }
    if (!aduLen) return;

    uint16_t txFlags = raw ? TF_RAW_PDU : 0;
    if (res.exception) {
        txFlags |= TF_EXCEPTION;
        ctx_.stats.exceptions.fetch_add(1, std::memory_order_relaxed);
    }

    // --- Инжектор отказов: порча контрольной суммы
    // Портить контрольную сумму есть смысл только там, где она есть. На канале
    // сообщений её считает драйвер, и испортить её мы не можем — вместо тихого
    // бездействия портим последний байт данных и честно помечаем это.
    if (fault.enabled && fault.corruptPercent > 0 &&
        (rnd() % 100u) < fault.corruptPercent) {
        aduOut[aduLen - 1] ^= 0xFF;
        txFlags |= TF_INJECTED;
        if (!raw) txFlags |= TF_CRC_ERROR;
    }

    if (s.write(aduOut, aduLen) < 0) {
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    ctx_.log.add(ctx_.cfg.id, DIR_TX, ctx_.cfg.mode, ROLE_SLAVE, aduOut, aduLen, txFlags,
             f.unit, res.pdu.len ? res.pdu[0] : 0, res.exception);
}

// =========================================================== Сессия master ===
bool ModbusSession::buildPollPdu(const PollDef& p, PduBuf& out) {
    switch (p.fc) {
        case FC_READ_COILS: case FC_READ_DISCRETE_INPUTS:
        case FC_READ_HOLDING: case FC_READ_INPUT:
            return req::read(out, p.fc, p.address, p.quantity);
        case FC_READ_EXCEPTION_STATUS:  return req::readExceptionStatus(out);
        case FC_DIAGNOSTICS:            return req::diagnostics(out, p.sub1, p.sub2);
        case FC_GET_COMM_EVENT_CNT:     return req::getCommEventCounter(out);
        case FC_GET_COMM_EVENT_LOG:     return req::getCommEventLog(out);
        case FC_REPORT_SERVER_ID:       return req::reportServerId(out);
        case FC_READ_FILE_RECORD:       return req::readFileRecord(out, p.sub1, p.sub2, p.quantity);
        case FC_READ_FIFO_QUEUE:        return req::readFifoQueue(out, p.address);
        case FC_ENCAPSULATED:           return req::readDeviceIdent(out, uint8_t(p.sub1 ? p.sub1 : 1),
                                                                   uint8_t(p.sub2));
        // Функция 23 в опросе не выполняется: она обязана записать хотя бы
        // один регистр, а данных для записи у опроса нет. Прежде здесь
        // писался ноль в первый регистр диапазона — на каждом цикле опроса.
        // Чтение вместе с записью делает определение записи (WriteDef).
        default:
            return false;
    }
}

bool ModbusSession::buildWritePdu(const WriteRequest& w, PduBuf& out) {
    switch (w.fc) {
        case FC_WRITE_SINGLE_COIL:
            return req::writeSingleCoil(out, w.address, !w.bits.empty() && w.bits[0]);
        case FC_WRITE_SINGLE_REG:
            return req::writeSingleReg(out, w.address, w.regs.empty() ? 0 : w.regs[0]);
        case FC_WRITE_MULTI_COILS: {
            std::vector<uint8_t> packed(size_t((w.quantity + 7) / 8), 0);
            for (uint16_t i = 0; i < w.quantity && i < w.bits.size(); ++i)
                if (w.bits[i]) packed[i >> 3] |= uint8_t(1u << (i & 7));
            return req::writeMultiCoils(out, w.address, w.quantity, packed.data());
        }
        case FC_WRITE_MULTI_REGS: {
            if (w.regs.size() < w.quantity) return false;
            return req::writeMultiRegs(out, w.address, w.quantity, w.regs.data());
        }
        case FC_MASK_WRITE_REG:
            return req::maskWriteReg(out, w.address, w.andMask, w.orMask);
        case FC_WRITE_FILE_RECORD:
            if (w.regs.empty()) return false;
            return req::writeFileRecord(out, w.sub1, w.sub2, uint16_t(w.regs.size()), w.regs.data());
        case FC_RW_MULTI_REGS: {
            if (w.regs.empty()) return false;
            const uint16_t rAddr = w.readQuantity ? w.readAddress : w.address;
            const uint16_t rQty  = w.readQuantity ? w.readQuantity : w.quantity;
            return req::readWriteMultiRegs(out, rAddr, rQty,
                                           w.address, uint16_t(w.regs.size()), w.regs.data());
        }
        case FC_DIAGNOSTICS:
            return req::diagnostics(out, w.sub1, w.sub2);
        default:
            return false;
    }
}

// Определение записи -> разовый запрос. Одна точка перевода: и периодическая
// отправка, и кнопка «Отправить» идут через неё, поэтому расходиться не могут.
void ModbusSession::writeDefToRequest(const WriteDef& d, WriteRequest& out) {
    out.linkId   = d.linkId;
    out.unitId   = d.unitId;
    out.fc       = d.fc;
    out.address  = d.address;
    out.quantity = d.effectiveQuantity();
    out.regs     = d.regs;
    out.bits     = d.bits;
    out.andMask  = d.andMask;
    out.orMask   = d.orMask;
    out.readAddress  = d.readAddress;
    out.readQuantity = d.readQuantity;
    if (d.isBitFc()) out.bits.resize(out.quantity, 0);
    else             out.regs.resize(out.quantity, 0);
}

// Выбрать следующее определение записи, которому пора отправляться: сперва то,
// что запросил пользователь кнопкой, затем назревшее по периоду. Обход
// круговой — по той же причине, что и у опросов.
bool ModbusSession::takeDueWrite(WriteDef& out, std::shared_ptr<WriteState>& state, uint64_t& waitUs) {
    const uint64_t nowUs = nowMicros();
    std::lock_guard g(ctx_.proj.cfgMtx);
    const size_t n = ctx_.proj.writes.size();
    if (!n) return false;
    for (size_t k = 0; k < n; ++k) {
        const size_t i = (ctx_.shared.writeCursor + k) % n;
        const WriteDef& d = ctx_.proj.writes[i];
        if (d.linkId != ctx_.cfg.id) continue;
        if (i >= ctx_.proj.writeStates.size()) continue;
        WriteState& ws = *ctx_.proj.writeStates[i];

        if (ws.trigger.exchange(false)) {
            out = d;
            state = ctx_.proj.writeStates[i];
            ctx_.shared.writeCursor = (i + 1) % n;
            return true;
        }
        if (!d.enabled || !d.periodic) continue;

        uint64_t due;
        {
            std::lock_guard wg(ws.mtx);
            due = ws.nextDueUs;
        }
        if (due <= nowUs) {
            out = d;
            state = ctx_.proj.writeStates[i];
            ctx_.shared.writeCursor = (i + 1) % n;
            return true;
        }
        const uint64_t left = due - nowUs;
        if (left < waitUs) waitUs = left;
    }
    return false;
}

// Обмен по каналу сообщений. Отличие от потокового не только в отсутствии
// обрамления: ответ приходит целиком одной посылкой, поэтому ждать его циклом
// с досборкой не нужно — достаточно одного чтения с тайм-аутом.
bool ModbusSession::transactMessage(IChannel& s, uint8_t unit, const PduBuf& pdu,
                                    uint8_t* respPdu, uint16_t& respLen, uint32_t& rttUs,
                                    std::string& err, uint8_t& exc) {
    // Выбрасываем всё, что осталось от прошлых обменов. Без этого один
    // тайм-аут сдвигает все последующие ответы на запрос назад, и сдвиг уже не
    // проходит сам: каждый следующий ответ снова оказывается чужим.
    s.purge();

    const uint64_t t0 = nowMicros();

    if (s.write(pdu.data, pdu.len) < 0) {
        err = s.lastError()[0] ? s.lastError() : "Ошибка передачи";
        ctx_.stats.errOther.fetch_add(1);
        failKind_ = FAIL_LINK;
        return false;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    ctx_.log.add(ctx_.cfg.id, DIR_TX, ctx_.cfg.mode, ROLE_MASTER, pdu.data, pdu.len, TF_RAW_PDU,
                 unit, pdu[0], 0);

    uint8_t buf[kMaxPdu];
    const int n = s.read(buf, int(sizeof(buf)), int(ctx_.cfg.responseTimeoutMs));
    if (n == CH_TIMEOUT || n == 0) {
        err = "Нет ответа (тайм-аут)";
        failKind_ = FAIL_TIMEOUT;
        ctx_.stats.errTimeout.fetch_add(1);
        ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, "Тайм-аут ожидания ответа", TF_TIMEOUT);
        // Ответ мог просто опоздать и придёт, когда мы уже спросим о другом.
        // Отличить его от нужного нечем — номера транзакции в этой среде нет, —
        // поэтому сбрасываем разговор целиком.
        std::string rerr;
        if (!s.reset(rerr))
            ctx_.log.addNote(ctx_.cfg.id, DIR_ERR,
                             ("Не удалось сбросить путь: " + rerr).c_str(), TF_LINK_ERROR);
        return false;
    }
    if (n < 0) {
        err = s.lastError()[0] ? s.lastError() : "Ошибка приёма";
        ctx_.stats.errOther.fetch_add(1);
        failKind_ = FAIL_LINK;
        return false;
    }

    // Пришедшее должно отвечать на спрошенное. В среде без номера транзакции это
    // единственная проверка соответствия, какая вообще возможна, — и она ловит
    // самый неприятный случай: чужой ответ, который внешне выглядит правильным.
    if ((buf[0] & 0x7F) != (pdu[0] & 0x7F)) {
        char b[128];
        std::snprintf(b, sizeof(b), "Ответ не на этот запрос: спросили %02X, пришло %02X",
                      unsigned(pdu[0]), unsigned(buf[0]));
        ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, b, TF_LEN_ERROR);
        ctx_.stats.errOther.fetch_add(1);
        err = b;
        failKind_ = FAIL_FRAME;
        std::string rerr;
        s.reset(rerr);
        return false;
    }

    ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
    const bool excFrame = n >= 2 && (buf[0] & 0x80);
    ctx_.log.add(ctx_.cfg.id, DIR_RX, ctx_.cfg.mode, ROLE_MASTER, buf, uint16_t(n),
                 uint16_t(TF_RAW_PDU | (excFrame ? TF_EXCEPTION : 0)), unit, buf[0],
                 excFrame ? buf[1] : 0);

    rttUs = uint32_t(nowMicros() - t0);
    ctx_.stats.lastRoundTripUs.store(rttUs);

    respLen = uint16_t(n > int(kMaxPdu) ? kMaxPdu : n);
    std::memcpy(respPdu, buf, respLen);
    if (respPdu[0] & 0x80) {
        exc = (respLen >= 2) ? respPdu[1] : 0;
        ctx_.stats.exceptions.fetch_add(1);
        err = excName(exc);
    }
    return true;
}

// Функции, которые по стандарту можно слать широковещательно: запись.
static bool isBroadcastWrite(uint8_t fc) {
    return fc == FC_WRITE_SINGLE_COIL || fc == FC_WRITE_SINGLE_REG ||
           fc == FC_WRITE_MULTI_COILS || fc == FC_WRITE_MULTI_REGS ||
           fc == FC_MASK_WRITE_REG || fc == FC_WRITE_FILE_RECORD;
}

bool ModbusSession::writeAcknowledged(const PduBuf& reqPdu, const uint8_t* resp, uint16_t respLen,
                                      std::string& why) const {
    if (broadcastSent_) return true;          // подтверждать некому
    const RespInfo ri = parseResponse(resp, respLen, reqPdu.data, reqPdu.len);
    if (ri.ok) return true;
    why = ri.error ? ri.error : "Подтверждение записи не разобрано";
    return false;
}

bool ModbusSession::transact(IChannel& s, uint8_t unit, const PduBuf& pdu,
                               uint8_t* respPdu, uint16_t& respLen, uint32_t& rttUs,
                               std::string& err, uint8_t& exc) {
    respLen = 0;
    exc = 0;
    err.clear();
    failKind_ = FAIL_NONE;
    broadcastSent_ = false;

    // Канал сообщений (Modbus Plus): посылаем готовый PDU и ждём ответный PDU.
    // Ни кадра, ни контрольной суммы, ни разбора потока — всё это дело драйвера.
    if (!s.caps().stream) return transactMessage(s, unit, pdu, respPdu, respLen, rttUs, err, exc);

    const uint16_t tid = ctx_.cfg.retainTid ? ctx_.shared.seq.fetch_add(1) + 1 : 1;
    uint8_t adu[kMaxAduAscii];
    const uint16_t aduLen = buildAdu(ctx_.cfg.mode, unit, tid, pdu.data, pdu.len, adu);
    if (!aduLen) { err = "Не удалось собрать кадр"; return false; }

    FrameAssembler fa;
    fa.configure(ctx_.cfg.mode, ROLE_MASTER);
    if (ctx_.cfg.mode == MODE_RTU || ctx_.cfg.mode == MODE_ASCII) s.purge();

    const uint64_t t0 = nowMicros();
    if (s.write(adu, aduLen) < 0) {
        err = "Ошибка передачи";
        ctx_.stats.errOther.fetch_add(1);
        failKind_ = FAIL_LINK;
        return false;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    ctx_.log.add(ctx_.cfg.id, DIR_TX, ctx_.cfg.mode, ROLE_MASTER, adu, aduLen, 0, unit, pdu[0], 0);

    // Широковещательный запрос (адрес 0) остаётся без ответа только там, где
    // он вообще бывает: на последовательной линии и только для записи. В
    // Modbus TCP адрес 0 — обычное обращение к самому прибору, и ответ на него
    // приходит; а широковещательное чтение бессмысленно — ждём ответ как
    // обычно, и если его нет, это честный тайм-аут, а не «успех без данных».
    if (unit == 0 && ctx_.cfg.mode != MODE_TCP && isBroadcastWrite(pdu[0])) {
        rttUs = uint32_t(nowMicros() - t0);
        broadcastSent_ = true;
        return true;
    }

    const uint64_t deadline = t0 + uint64_t(ctx_.cfg.responseTimeoutMs) * 1000ull;
    uint8_t buf[1024];
    for (;;) {
        if (stop()) { err = "Остановлено"; return false; }
        const uint64_t now = nowMicros();
        if (now >= deadline) break;
        const int left = int((deadline - now) / 1000) + 1;

        const int n = s.read(buf, int(sizeof(buf)), left > 50 ? 50 : left);
        if (n == CH_ERROR) {
            if (s.errorIsFatal()) {
                err = "Соединение потеряно";
                ctx_.stats.errOther.fetch_add(1);
                failKind_ = FAIL_LINK;
                return false;
            }
            // COM-порт: считаем это отсутствием данных и ждём дальше до тайм-аута.
            ctx_.stats.errOther.fetch_add(1);
            continue;
        }
        if (n > 0) {
            fa.push(buf, size_t(n));
            if (s.idleAfterRead() || ctx_.cfg.mode != MODE_RTU) fa.onGap();
        } else {
            fa.onGap();
        }

        Frame f;
        while (fa.next(f)) {
            ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
            uint16_t flags = 0;
            if (!f.crcOk) flags |= TF_CRC_ERROR;
            if (!f.lenOk) flags |= TF_LEN_ERROR;
            // Принятый ответ-исключение помечается в мониторе так же, как
            // отправленный слейвом: раньше подсвечивалась только строка слейва.
            const bool excFrame = f.crcOk && f.pduLen >= 2 && (f.pdu[0] & 0x80);
            if (excFrame) flags |= TF_EXCEPTION;
            ctx_.log.add(ctx_.cfg.id, DIR_RX, ctx_.cfg.mode, ROLE_MASTER, f.raw, f.rawLen, flags,
                     f.unit, f.pduLen ? f.pdu[0] : 0, excFrame ? f.pdu[1] : 0);

            if (!f.crcOk) {
                err = (ctx_.cfg.mode == MODE_ASCII) ? "Ошибка LRC в ответе" : "Ошибка CRC в ответе";
                ctx_.stats.errCrc.fetch_add(1);
                failKind_ = FAIL_FRAME;
                return false;
            }
            if (ctx_.cfg.mode == MODE_TCP && f.tid != tid) continue;   // чужая транзакция
            if (f.unit != unit) continue;                          // чужой адрес

            rttUs = uint32_t(nowMicros() - t0);
            ctx_.stats.lastRoundTripUs.store(rttUs);
            respLen = f.pduLen;
            if (respLen > kMaxPdu) respLen = kMaxPdu;
            std::memcpy(respPdu, f.pdu, respLen);
            if (respPdu[0] & 0x80) {
                exc = (respLen >= 2) ? respPdu[1] : 0;
                ctx_.stats.exceptions.fetch_add(1);
                err = excName(exc);
                return true;   // ответ получен, но это исключение
            }
            return true;
        }
    }

    err = "Нет ответа (тайм-аут)";
    ctx_.stats.errTimeout.fetch_add(1);
    ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, "Тайм-аут ожидания ответа", TF_TIMEOUT);
    failKind_ = FAIL_TIMEOUT;
    return false;
}

void ModbusSession::applyPollResult(PollState& ps, const PollDef& p, const uint8_t* pdu, uint16_t len,
                                 const PduBuf& reqPdu, uint32_t rttUs) {
    RespInfo ri = parseResponse(pdu, len, reqPdu.data, reqPdu.len);

    std::lock_guard g(ps.mtx);
    ++ps.rx;
    ps.lastUs = rttUs;
    if (rttUs < ps.minUs) ps.minUs = rttUs;
    if (rttUs > ps.maxUs) ps.maxUs = rttUs;
    ps.avgUs = ps.avgUs ? (ps.avgUs * 0.9 + rttUs * 0.1) : rttUs;

    // Метка времени — момент получения ответа, а не отправки запроса: именно
    // в этот момент значение стало известно. Источник местный: в Modbus
    // устройство своего времени не сообщает.
    ps.timeUs     = nowWallMicros();
    ps.timeSource = TS_LOCAL;

    if (!ri.ok) {
        ++ps.errs;
        ps.valid = false;
        ps.lastError = ri.error ? ri.error : "Ошибка разбора ответа";
        if (ri.exception) { ++ps.excs; ps.lastExc = ri.exception; }
        ps.quality = TagQuality::bad(ri.exception ? QR_PROTOCOL_ERROR : QR_BAD_FRAME);
        return;
    }
    ps.lastExc = 0;
    ps.lastError.clear();
    ps.valid = true;
    ps.lastOkMs = nowMillis();
    ps.quality  = TagQuality::ok();

    if (p.isBitFc()) {
        ps.bits.assign(p.quantity, 0);
        for (uint16_t i = 0; i < p.quantity && (i >> 3) < ri.dataLen; ++i)
            ps.bits[i] = uint8_t((ri.data[i >> 3] >> (i & 7)) & 1u);
        ps.regs.clear();
    } else if (p.fc == FC_READ_HOLDING || p.fc == FC_READ_INPUT || p.fc == FC_RW_MULTI_REGS) {
        const uint16_t cnt = uint16_t(ri.dataLen / 2);
        ps.regs.assign(cnt, 0);
        for (uint16_t i = 0; i < cnt; ++i) ps.regs[i] = rd16(ri.data + i * 2);
        ps.bits.clear();
    } else if (p.fc == FC_READ_FIFO_QUEUE) {
        const uint16_t cnt = uint16_t(ri.dataLen / 2);
        ps.regs.assign(cnt, 0);
        for (uint16_t i = 0; i < cnt; ++i) ps.regs[i] = rd16(ri.data + i * 2);
    } else {
        ps.raw.assign(ri.data, ri.data + ri.dataLen);
        ps.regs.clear();
        ps.bits.clear();
    }
}

// Однократные определения выполняются при каждом подключении канала: линия
// могла пропасть надолго, и то, что мы прочитали до обрыва, за это время могло
// измениться. В 104 это называется общим опросом и делается ровно по той же
// причине.
void ModbusSession::queueInterrogation() {
    std::lock_guard g(ctx_.proj.cfgMtx);
    for (size_t i = 0; i < ctx_.proj.polls.size() && i < ctx_.proj.pollStates.size(); ++i) {
        const PollDef& p = ctx_.proj.polls[i];
        if (p.linkId != ctx_.cfg.id || !p.enabled) continue;
        if (p.mode != XM_INTERROGATION) continue;
        ctx_.proj.pollStates[i]->trigger.store(true);
    }
}

void ModbusSession::noteValueChanges(const PollDef& p, const PollState& ps,
                                     const std::vector<uint16_t>& oldRegs,
                                     const std::vector<uint8_t>& oldBits) {
    Event ev;
    ev.kind     = EV_VALUE;
    ev.linkId   = ctx_.cfg.id;
    ev.defId    = p.id;
    ev.table    = p.table();
    ev.value.quality    = ps.quality;
    ev.value.timeUs     = ps.timeUs;
    ev.value.timeSource = ps.timeSource;
    ev.setNote(p.name.c_str());

    if (p.isBitFc()) {
        for (size_t i = 0; i < ps.bits.size(); ++i) {
            if (i < oldBits.size() && oldBits[i] == ps.bits[i]) continue;
            ev.addr = p.address + uint32_t(i);
            ev.value.value = Variant::ofBool(ps.bits[i] != 0);
            ctx_.proj.events.push(ev);
        }
    } else {
        for (size_t i = 0; i < ps.regs.size(); ++i) {
            if (i < oldRegs.size() && oldRegs[i] == ps.regs[i]) continue;
            ev.addr = p.address + uint32_t(i);
            ev.value.value = Variant::ofU64(ps.regs[i], DT_UINT16);
            ctx_.proj.events.push(ev);
        }
    }
}

// Запись длиннее предела канала (LinkConfig::maxRegsPerRequest) не
// отправляем: устройство ответит исключением, а по частям запись не атомарна —
// при сбое второй части в устройстве осталась бы половина новых значений.
static bool writeOverLimit(const WriteRequest& w, uint16_t limit, std::string& msg) {
    if (!limit) return false;
    uint32_t n = 0;
    if (w.fc == FC_WRITE_MULTI_REGS || w.fc == FC_RW_MULTI_REGS)
        n = std::max<uint32_t>(w.quantity, uint32_t(w.regs.size()));
    if (w.fc == FC_RW_MULTI_REGS) n = std::max<uint32_t>(n, w.readQuantity);
    if (n <= limit) return false;
    char b[192];
    std::snprintf(b, sizeof(b),
                  "Запись %u регистров больше предела канала (%u в запросе) — разбейте её на "
                  "несколько записей", unsigned(n), unsigned(limit));
    msg = b;
    return true;
}

void ModbusSession::masterLoop(IChannel& s) {
    uint8_t respPdu[kMaxPdu];
    uint16_t respLen = 0;
    uint32_t rttUs = 0;
    std::string err;
    uint8_t exc = 0;

    queueInterrogation();

    while (!stop() && s.alive()) {
        // --- 1. Ручные записи вне очереди
        std::shared_ptr<WriteRequest> w = ctx_.host.takeQueuedWrite();
        if (w) {
            PduBuf pdu;
            std::string lim;
            if (writeOverLimit(*w, ctx_.cfg.maxRegsPerRequest, lim)) {
                ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, lim.c_str(), TF_LINK_ERROR);
                std::lock_guard g(w->mtx);
                w->error = lim;
                w->state.store(2);
            } else if (!buildWritePdu(*w, pdu)) {
                std::lock_guard g(w->mtx);
                w->error = "Недопустимые параметры записи";
                w->state.store(2);
            } else {
                const bool ok = transact(s, w->unitId, pdu, respPdu, respLen, rttUs, err, exc);
                // Ответ пришёл и это не исключение — ещё не «записано»: он
                // обязан повторять запрос (адрес, количество, значение).
                if (ok && !exc && !writeAcknowledged(pdu, respPdu, respLen, err)) {
                    ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, err.c_str(), TF_LEN_ERROR);
                    ctx_.stats.errOther.fetch_add(1);
                    exc = 0;
                    std::lock_guard g(w->mtx);
                    w->error = err;
                    w->state.store(2);
                } else {
                    std::lock_guard g(w->mtx);
                    if (ok && !exc) { w->error.clear(); w->state.store(1); }
                    else { w->error = err.empty() ? "Ошибка записи" : err; w->state.store(2); }
                }
            }
            if (ctx_.cfg.interFrameDelayMs) sleepMs(ctx_.cfg.interFrameDelayMs);
            continue;
        }

        uint64_t waitUs = 50000;   // 50 мс сна, если работы нет

        // --- 2. Определения записи: по кнопке и по периоду
        WriteDef wd;
        std::shared_ptr<WriteState> wsp;
        if (takeDueWrite(wd, wsp, waitUs)) {
            const uint64_t startUs = nowMicros();
            {
                std::lock_guard wg(wsp->mtx);
                const uint64_t period = uint64_t(wd.periodMs ? wd.periodMs : 1) * 1000ull;
                wsp->nextDueUs = (wsp->nextDueUs + period > startUs) ? (wsp->nextDueUs + period)
                                                                    : (startUs + period);
                ++wsp->tx;
            }
            WriteRequest wr;
            writeDefToRequest(wd, wr);
            PduBuf pdu;
            std::string lim;
            if (writeOverLimit(wr, ctx_.cfg.maxRegsPerRequest, lim)) {
                std::lock_guard wg(wsp->mtx);
                ++wsp->errs;
                wsp->lastError = lim;
            } else if (!buildWritePdu(wr, pdu)) {
                std::lock_guard wg(wsp->mtx);
                ++wsp->errs;
                wsp->lastError = "Недопустимые параметры записи";
            } else {
                bool ok = transact(s, wr.unitId, pdu, respPdu, respLen, rttUs, err, exc);
                if (ok && !exc && !writeAcknowledged(pdu, respPdu, respLen, err)) {
                    ctx_.log.addNote(ctx_.cfg.id, DIR_ERR, err.c_str(), TF_LEN_ERROR);
                    ctx_.stats.errOther.fetch_add(1);
                    ok = false;
                }
                std::lock_guard wg(wsp->mtx);
                wsp->lastUs = rttUs;
                if (ok && !exc) {
                    ++wsp->ok;
                    wsp->lastExc = 0;
                    wsp->lastError.clear();
                    wsp->lastOkMs = nowMillis();
                } else {
                    ++wsp->errs;
                    if (exc) { ++wsp->excs; wsp->lastExc = exc; }
                    wsp->lastError = err.empty() ? "Ошибка записи" : err;
                }
            }
            wsp->doneSeq.fetch_add(1);
            if (ctx_.cfg.interFrameDelayMs) sleepMs(ctx_.cfg.interFrameDelayMs);
            continue;
        }

        // --- 3. Следующий назревший опрос
        PollDef pd;
        std::shared_ptr<PollState> psp;      // держим состояние живым на время обмена
        uint64_t nowUs = nowMicros();

        {
            // Круговой обход: следующий цикл начинается с опроса, идущего после
            // предыдущего. Иначе «медленный» опрос (например, с тайм-аутом)
            // забирал бы все такты и остальные определения не выполнялись бы.
            std::lock_guard g(ctx_.proj.cfgMtx);
            const size_t n = ctx_.proj.polls.size();
            for (size_t k = 0; k < n; ++k) {
                const size_t i = (ctx_.shared.pollCursor + k) % n;
                const PollDef& p = ctx_.proj.polls[i];
                if (!p.enabled || p.linkId != ctx_.cfg.id) continue;
                if (i >= ctx_.proj.pollStates.size()) continue;
                PollState& ps = *ctx_.proj.pollStates[i];

                // Спонтанные определения не спрашивают: устройство пришлёт
                // само. У Modbus таких не бывает, но режим общий на все
                // протоколы, и цикл опроса обязан их пропускать.
                if (p.mode == XM_SPONTANEOUS) continue;

                // Однократное выполняется по флагу: при подключении канала и
                // по команде «Общий опрос». Расписания у него нет.
                if (p.mode == XM_INTERROGATION) {
                    if (!ps.trigger.exchange(false)) continue;
                    pd = p;
                    psp = ctx_.proj.pollStates[i];
                    ctx_.shared.pollCursor = (i + 1) % n;
                    break;
                }

                uint64_t due;
                {
                    std::lock_guard pg(ps.mtx);
                    due = ps.nextDueUs;
                }
                if (ps.trigger.exchange(false)) due = 0;   // «Общий опрос» по команде
                if (due <= nowUs) {
                    pd = p;
                    psp = ctx_.proj.pollStates[i];
                    ctx_.shared.pollCursor = (i + 1) % n;
                    break;
                }
                const uint64_t d = due - nowUs;
                if (d < waitUs) waitUs = d;
            }
        }

        if (!psp) {
            ctx_.host.waitForWork(waitUs);
            continue;
        }
        PollState& ps = *psp;

        // Планируем следующий срок до выполнения, чтобы период не «уплывал».
        {
            std::lock_guard pg(ps.mtx);
            if (pd.mode == XM_POLL) {
                const uint64_t period = uint64_t(pd.periodMs ? pd.periodMs : 1) * 1000ull;
                ps.nextDueUs = (ps.nextDueUs + period > nowUs) ? (ps.nextDueUs + period)
                                                              : (nowUs + period);
            }
            ++ps.tx;
        }

        PduBuf pdu;
        if (!buildPollPdu(pd, pdu)) {
            std::lock_guard pg(ps.mtx);
            ++ps.errs;
            ps.valid = false;
            ps.lastError = "Функция не поддерживается в режиме опроса";
            ps.quality   = TagQuality::bad(QR_PROTOCOL_ERROR);
            continue;
        }

        // Один запрос с повторами при тайм-ауте.
        auto exchange = [&](const PduBuf& q) {
            int attempt = 0;
            bool done = false;
            do {
                done = transact(s, pd.unitId, q, respPdu, respLen, rttUs, err, exc);
                if (done || stop()) break;
                ++attempt;
                if (attempt <= ctx_.cfg.retries)
                    ctx_.log.addNote(ctx_.cfg.id, DIR_INFO, "Повтор запроса", TF_RETRY);
            } while (attempt <= ctx_.cfg.retries);
            return done;
        };

        // Чтение регистров длиннее предела канала — частями: значение
        // float/int32/double целиком в одной части. Ответы частей собираются в
        // один ответ на весь опрос, и дальше всё идёт как при одном запросе.
        const uint16_t limit = ctx_.cfg.maxRegsPerRequest;
        const bool regRead = pd.fc == FC_READ_HOLDING || pd.fc == FC_READ_INPUT;
        std::vector<RegChunk> parts;
        if (regRead && limit && pd.quantity > limit) {
            // Границы частей — по раскладке значений опроса (PollDef::chunks):
            // у каждого значения в окне свой вид, и резать нужно между ними.
            parts = pd.chunks(limit);
            if (parts.empty()) {
                char b[192];
                std::snprintf(b, sizeof(b),
                              "В опросе есть значение длиннее предела канала (%u рег. в запросе) — "
                              "такое значение одним запросом не прочитать", unsigned(limit));
                std::lock_guard pg(ps.mtx);
                ++ps.errs;
                ps.valid = false;
                ps.lastError = b;
                ps.quality = TagQuality::bad(QR_PROTOCOL_ERROR);
                continue;
            }
        }

        bool ok = false;
        PduBuf failedPart;                 // часть, ответ на которую не разобрался
        char partNote[48] = {0};
        if (parts.size() <= 1) {
            ok = exchange(pdu);
        } else {
            uint8_t whole[kMaxPdu];
            size_t pos = 2;
            uint32_t total = 0;
            ok = true;
            for (size_t c = 0; c < parts.size(); ++c) {
                if (c && ctx_.cfg.interFrameDelayMs) sleepMs(ctx_.cfg.interFrameDelayMs);
                PollDef sub = pd;
                sub.address  = parts[c].addr;
                sub.quantity = parts[c].qty;
                PduBuf q;
                buildPollPdu(sub, q);
                if (!exchange(q)) { ok = false; break; }
                total += rttUs;
                const RespInfo ri = parseResponse(respPdu, respLen, q.data, q.len);
                if (!ri.ok || pos + ri.dataLen > sizeof(whole)) {
                    // Исключение или кривой ответ части: дальше не спрашиваем,
                    // опрос получает этот ответ (с запросом этой части).
                    failedPart = q;
                    std::snprintf(partNote, sizeof(partNote), " (часть %u–%u)",
                                  unsigned(sub.address), unsigned(sub.address + sub.quantity - 1));
                    break;
                }
                std::memcpy(whole + pos, ri.data, ri.dataLen);
                pos += ri.dataLen;
            }
            rttUs = total;
            if (ok && !failedPart.len) {
                whole[0] = pd.fc;
                whole[1] = uint8_t(pos - 2);
                respLen = uint16_t(pos);
                std::memcpy(respPdu, whole, pos);
            }
        }

        if (!s.alive()) break;

        if (!ok) {
            std::lock_guard pg(ps.mtx);
            // Молчание, испорченный кадр и обрыв линии — три разных отказа:
            // по ним ищут разные неисправности, поэтому и счётчик, и качество
            // у каждого свои.
            if (failKind_ == FAIL_FRAME) ++ps.errs;
            else                         ++ps.timeouts;
            ps.valid = false;
            ps.lastError = err;
            ps.lastExc = 0;
            // Прежнее значение остаётся на экране, но верить ему больше нельзя.
            ps.quality    = TagQuality::bad(!s.alive() || failKind_ == FAIL_LINK ? QR_NOT_CONNECTED
                                            : failKind_ == FAIL_FRAME           ? QR_BAD_FRAME
                                                                                : QR_TIMEOUT);
            ps.timeUs     = nowWallMicros();
            ps.timeSource = TS_LOCAL;
        } else {
            // Прежние значения нужны, чтобы в журнал попали именно изменения,
            // а не весь ответ целиком на каждом цикле.
            std::vector<uint16_t> oldRegs;
            std::vector<uint8_t>  oldBits;
            if (pd.traceChanges) {
                std::lock_guard pg(ps.mtx);
                oldRegs = ps.regs;
                oldBits = ps.bits;
            }
            applyPollResult(ps, pd, respPdu, respLen, failedPart.len ? failedPart : pdu, rttUs);
            if (partNote[0]) {
                std::lock_guard pg(ps.mtx);
                ps.lastError += partNote;
            }
            if (pd.traceChanges) {
                std::lock_guard pg(ps.mtx);
                noteValueChanges(pd, ps, oldRegs, oldBits);
            }
        }

        if (ctx_.cfg.interFrameDelayMs) sleepMs(ctx_.cfg.interFrameDelayMs);
    }

    // Линия закрылась: значения на экране остаются, но верить им больше
    // нельзя — иначе «хорошее качество» пережило бы саму связь.
    markPollsDisconnected();
}

// Одно событие на одну запись, а не на регистр: при записи сотни регистров
// журнал из ста строк не сказал бы больше, чем одна строка про диапазон.
void ModbusSession::noteMasterWriteEvent(int deviceId, const WriteMark& m, uint16_t value) {
    Event ev;
    ev.kind     = EV_VALUE;
    ev.linkId   = ctx_.cfg.id;
    ev.deviceId = deviceId;
    ev.table    = m.table;
    ev.addr     = m.addr;
    ev.value.quality    = TagQuality::ok();
    ev.value.timeUs     = nowWallMicros();
    ev.value.timeSource = TS_LOCAL;

    char b[96];
    if (m.count == 1) {
        ev.value.value = SlaveDevice::isBitTable(m.table)
                             ? Variant::ofBool(value != 0)
                             : Variant::ofU64(value, DT_UINT16);
        std::snprintf(b, sizeof(b), "Запись мастера, FC%02u", unsigned(m.fc));
    } else {
        // Значение не ставим намеренно: одно число не описало бы диапазон, а
        // врать в журнале хуже, чем промолчать.
        std::snprintf(b, sizeof(b), "Запись мастера, FC%02u, %u подряд",
                      unsigned(m.fc), unsigned(m.count));
    }
    ev.setNote(b);
    ctx_.proj.events.push(ev);
}

void ModbusSession::noteLinkEvent(bool up, const char* why) {
    Event ev;
    ev.kind   = EV_LINK;
    ev.linkId = ctx_.cfg.id;
    ev.value.quality    = up ? TagQuality::ok() : TagQuality::bad(QR_NOT_CONNECTED);
    ev.value.timeUs     = nowWallMicros();
    ev.value.timeSource = TS_LOCAL;
    ev.setNote(why);
    ctx_.proj.events.push(ev);
}

void ModbusSession::markPollsDisconnected() {
    const uint64_t now = nowWallMicros();
    std::lock_guard g(ctx_.proj.cfgMtx);
    for (size_t i = 0; i < ctx_.proj.polls.size() && i < ctx_.proj.pollStates.size(); ++i) {
        if (ctx_.proj.polls[i].linkId != ctx_.cfg.id) continue;
        PollState& ps = *ctx_.proj.pollStates[i];
        std::lock_guard pg(ps.mtx);
        if (ps.quality.reason == QR_NEVER_READ) continue;   // по нему и не было обмена
        ps.quality    = TagQuality::bad(QR_NOT_CONNECTED);
        ps.timeUs     = now;
        ps.timeSource = TS_LOCAL;
    }
}

ProtocolPtr makeProtocol(const LinkConfig& cfg) {
    // Единственное место, где программа выбирает протокол. Среда об этом ничего
    // не знает: по TCP одинаково ходят и Modbus, и МЭК 104.
    if (cfg.protocol == PROTO_IEC104) return ProtocolPtr(new Iec104Protocol());
    if (cfg.protocol == PROTO_IEC101) return ProtocolPtr(new Iec101Protocol());
    if (cfg.protocol == PROTO_MBUS)   return ProtocolPtr(new MbusProtocol());
    if (cfg.protocol == PROTO_BACNET) return ProtocolPtr(new BacnetProtocol());
    if (cfg.protocol == PROTO_EIP)    return ProtocolPtr(new EipProtocol());
    return ProtocolPtr(new ModbusProtocol());
}

}  // namespace mb
