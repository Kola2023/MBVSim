#include "pdu.h"

#include "traffic.h"   // nowMillis() — время отметки записи мастера

#include <cstdlib>

namespace mb {

// ---------------------------------------------------------------- helpers ---
static inline SlaveResult makeExc(SlaveDevice& dev, uint8_t fc, uint8_t code) {
    SlaveResult r;
    r.exception = code;
    r.pdu.push(uint8_t(fc | 0x80));
    r.pdu.push(code);
    ++dev.counters.busExcErr;
    ++dev.excFrames;
    return r;
}

static inline SlaveResult makeSilent(SlaveDevice& dev) {
    SlaveResult r;
    r.respond = false;
    ++dev.counters.serverNoResp;
    return r;
}

// Разрешена ли принудительная ошибка для этой функции.
static bool faultAppliesTo(const FaultConfig& f, uint8_t fc) {
    if (f.forcedFcMask == 0) return true;
    for (int i = 0; i < kFaultFcCount; ++i)
        if (kFaultFcList[i] == fc) return (f.forcedFcMask >> i) & 1u;
    return false;
}

// ============================================================================
//                          Сторона slave
// ============================================================================
// Устройство сейчас только слушает линию: так настроено в инжекторе отказов
// или в этот режим его перевёл мастер (FC08, подфункция 04).
static bool listenOnlyNow(const SlaveDevice& dev) {
    return dev.listenOnlyForced || (dev.fault.enabled && dev.fault.listenOnly);
}

static SlaveResult slaveProcessCore(SlaveDevice& dev, const uint8_t* req, size_t len, bool broadcast);

// Обёртка над разбором запроса ведёт то, что стандарт называет событиями
// связи: журнал FC12 и счётчик FC11. Раньше оба были пустыми — мастер,
// который сверяет по счётчику, выполнилась ли команда, видел вечный ноль.
SlaveResult slaveProcess(SlaveDevice& dev, const uint8_t* req, size_t len, bool broadcast) {
    const bool listening = listenOnlyNow(dev);
    SlaveResult r = slaveProcessCore(dev, req, len, broadcast);
    if (len < 1) return r;
    const uint8_t fc = req[0];

    // Событие приёма: бит 7 — признак, бит 6 — широковещательный запрос,
    // бит 5 — устройство в режиме Listen Only.
    dev.pushEvent(uint8_t(0x80 | (broadcast ? 0x40 : 0) | (listening ? 0x20 : 0)));
    if (r.respond) {
        // Событие передачи: бит 6 — признак; младшие биты говорят, каким
        // исключением ответили.
        uint8_t tx = 0x40;
        switch (r.exception) {
            case 0: break;
            case EX_ILLEGAL_FUNCTION: case EX_ILLEGAL_DATA_ADDRESS: case EX_ILLEGAL_DATA_VALUE:
                tx |= 0x01; break;
            case EX_SERVER_FAILURE: tx |= 0x02; break;
            case EX_ACKNOWLEDGE: case EX_SERVER_BUSY: tx |= 0x04; break;
            case EX_NEGATIVE_ACK: tx |= 0x08; break;
            default: tx |= 0x02; break;
        }
        dev.pushEvent(tx);
    }
    // Счётчик событий растёт на каждом успешно выполненном запросе. Ответы-
    // исключения и сами запросы счётчика и журнала (11 и 12) его не трогают —
    // иначе мастер не смог бы по двум чтениям понять, выполнилась ли команда
    // между ними.
    const bool done = !r.exception && (r.respond || (broadcast && !listening));
    if (done && fc != FC_GET_COMM_EVENT_CNT && fc != FC_GET_COMM_EVENT_LOG) ++dev.eventCounter;
    return r;
}

static SlaveResult slaveProcessCore(SlaveDevice& dev, const uint8_t* req, size_t len, bool broadcast) {
    SlaveResult r;
    if (len < 1) return makeSilent(dev);

    const uint8_t fc = req[0];
    ++dev.counters.busMessage;
    ++dev.counters.serverMessage;
    ++dev.messageCounter;
    ++dev.rxFrames;

    // --- Режим Listen Only: устройство принимает запросы, но молчит. Вывести
    // из него может только «перезапуск обмена» (FC08/01), и на сам этот запрос
    // ответа тоже нет — так в стандарте: устройство перезапускается молча.
    if (listenOnlyNow(dev)) {
        const bool isRestart = (fc == FC_DIAGNOSTICS && len >= 5 &&
                                rd16(req + 1) == DIAG_RESTART_COMM);
        if (isRestart) {
            if (rd16(req + 3) == 0xFF00) dev.eventLog.clear();
            dev.listenOnlyForced = false;
            dev.fault.listenOnly = false;
            dev.pushEvent(0x00);              // событие «перезапуск обмена»
        }
        return makeSilent(dev);
    }

    // --- Принудительное исключение (инжектор отказов).
    if (dev.fault.enabled && dev.fault.forcedException && faultAppliesTo(dev.fault, fc)) {
        if (broadcast) return makeSilent(dev);
        return makeExc(dev, fc, dev.fault.forcedException);
    }

    PduBuf& o = r.pdu;

    switch (fc) {

    // -------------------------------------------- 01/02 чтение дискретных ---
    case FC_READ_COILS:
    case FC_READ_DISCRETE_INPUTS: {
        if (len != 5) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t start = rd16(req + 1);
        const uint16_t qty   = rd16(req + 3);
        if (qty < 1 || qty > 2000) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(start) + qty > 0x10000) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        const Table t = (fc == FC_READ_COILS) ? TBL_COIL : TBL_DISCRETE;
        BitTable& tb = dev.bits(t);
        if (dev.strictAddress && !tb.rangeDefined(start, qty))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        const uint8_t bc = uint8_t((qty + 7) / 8);
        o.push(fc); o.push(bc);
        uint8_t acc = 0;
        for (uint16_t i = 0; i < qty; ++i) {
            if (tb.get(uint16_t(start + i))) acc |= uint8_t(1u << (i & 7));
            if ((i & 7) == 7) { o.push(acc); acc = 0; }
        }
        if (qty & 7) o.push(acc);
        break;
    }

    // ---------------------------------------------- 03/04 чтение регистров --
    case FC_READ_HOLDING:
    case FC_READ_INPUT: {
        if (len != 5) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t start = rd16(req + 1);
        const uint16_t qty   = rd16(req + 3);
        if (qty < 1 || qty > 125) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(start) + qty > 0x10000) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        const Table t = (fc == FC_READ_HOLDING) ? TBL_HOLDING : TBL_INPUT;
        RegTable& rt = dev.regs(t);
        if (dev.strictAddress && !rt.rangeDefined(start, qty))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        o.push(fc); o.push(uint8_t(qty * 2));
        for (uint16_t i = 0; i < qty; ++i) o.push16(rt.get(uint16_t(start + i)));
        break;
    }

    // ------------------------------------------------ 05 запись одного бита -
    case FC_WRITE_SINGLE_COIL: {
        if (len != 5) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t addr = rd16(req + 1);
        const uint16_t val  = rd16(req + 3);
        if (val != 0x0000 && val != 0xFF00) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (dev.strictAddress && !dev.coil.defined(addr))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        dev.coil.set(addr, val == 0xFF00);
        dev.noteMasterWrite(TBL_COIL, addr, 1, fc, nowMillis());
        o.append(req, 5);
        break;
    }

    // -------------------------------------------- 06 запись одного регистра -
    case FC_WRITE_SINGLE_REG: {
        if (len != 5) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t addr = rd16(req + 1);
        const uint16_t val  = rd16(req + 3);
        if (dev.strictAddress && !dev.holding.defined(addr))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        dev.holding.set(addr, val);
        dev.noteMasterWrite(TBL_HOLDING, addr, 1, fc, nowMillis());
        o.append(req, 5);
        break;
    }

    // ----------------------------------------- 07 чтение статуса исключений -
    case FC_READ_EXCEPTION_STATUS: {
        if (len != 1) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        o.push(fc); o.push(dev.exceptionStatus);
        break;
    }

    // ------------------------------------------------------ 08 диагностика --
    case FC_DIAGNOSTICS: {
        if (len < 3) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t sub  = rd16(req + 1);
        // «Вернуть данные запроса» — эхо: данных может быть сколько угодно, а
        // не только одно слово, и возвращаются они как пришли.
        if (sub == DIAG_RETURN_QUERY) {
            o.append(req, len);
            break;
        }
        if (len != 5) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t data = rd16(req + 3);
        uint16_t out = data;
        switch (sub) {
            case DIAG_RESTART_COMM:
                // Поле данных — только 0000 или FF00 (FF00 заодно чистит журнал).
                if (data != 0x0000 && data != 0xFF00)
                    return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
                if (data == 0xFF00) dev.eventLog.clear();
                dev.eventCounter = 0;
                dev.listenOnlyForced = false;
                dev.fault.listenOnly = false;
                dev.pushEvent(0x00);          // событие «перезапуск обмена»
                out = data;
                break;
            case DIAG_RETURN_DIAG_REG:     out = dev.counters.diagRegister; break;
            case DIAG_CHANGE_DELIMITER:    out = data; break;
            case DIAG_FORCE_LISTEN_ONLY:
                // Только сам режим: остальные настройки инжектора отказов
                // (потери, задержки, принудительное исключение) команда
                // мастера включать не должна.
                dev.listenOnlyForced = true;
                dev.pushEvent(0x04);          // событие «вошёл в Listen Only»
                return makeSilent(dev);
            case DIAG_CLEAR_COUNTERS:
                dev.counters.clear();
                dev.eventLog.clear();
                out = data;
                break;
            case DIAG_BUS_MSG_COUNT:       out = dev.counters.busMessage;    break;
            case DIAG_BUS_COMM_ERR_COUNT:  out = dev.counters.busCommErr;    break;
            case DIAG_BUS_EXC_ERR_COUNT:   out = dev.counters.busExcErr;     break;
            case DIAG_SERVER_MSG_COUNT:    out = dev.counters.serverMessage; break;
            case DIAG_SERVER_NORESP_COUNT: out = dev.counters.serverNoResp;  break;
            case DIAG_SERVER_NAK_COUNT:    out = dev.counters.serverNak;     break;
            case DIAG_SERVER_BUSY_COUNT:   out = dev.counters.serverBusy;    break;
            case DIAG_BUS_OVERRUN_COUNT:   out = dev.counters.busCharOvr;    break;
            case DIAG_CLEAR_OVERRUN:       dev.counters.busCharOvr = 0; out = data; break;
            default:                       return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        }
        o.push(fc); o.push16(sub); o.push16(out);
        break;
    }

    // -------------------------------------------- 11 счётчик событий связи --
    case FC_GET_COMM_EVENT_CNT: {
        if (len != 1) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        o.push(fc);
        o.push16(0x0000);              // статус: 0x0000 — свободен, 0xFFFF — занят
        o.push16(dev.eventCounter);
        break;
    }

    // ------------------------------------------------ 12 журнал событий -----
    case FC_GET_COMM_EVENT_LOG: {
        if (len != 1) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        size_t n = dev.eventLog.size();
        if (n > 64) n = 64;
        o.push(fc);
        o.push(uint8_t(6 + n));
        o.push16(0x0000);
        o.push16(dev.eventCounter);
        o.push16(dev.messageCounter);
        for (size_t i = 0; i < n; ++i) o.push(dev.eventLog[i]);
        break;
    }

    // -------------------------------------------- 15 запись группы битов ----
    case FC_WRITE_MULTI_COILS: {
        if (len < 7) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t start = rd16(req + 1);
        const uint16_t qty   = rd16(req + 3);
        const uint8_t  bc    = req[5];
        if (qty < 1 || qty > 0x07B0) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (bc != (qty + 7) / 8 || len != size_t(6) + bc)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(start) + qty > 0x10000) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        if (dev.strictAddress && !dev.coil.rangeDefined(start, qty))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        for (uint16_t i = 0; i < qty; ++i) {
            const bool v = (req[6 + (i >> 3)] >> (i & 7)) & 1u;
            dev.coil.set(uint16_t(start + i), v);
        }
        dev.noteMasterWrite(TBL_COIL, start, qty, fc, nowMillis());
        o.push(fc); o.push16(start); o.push16(qty);
        break;
    }

    // ---------------------------------------- 16 запись группы регистров ----
    case FC_WRITE_MULTI_REGS: {
        if (len < 7) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t start = rd16(req + 1);
        const uint16_t qty   = rd16(req + 3);
        const uint8_t  bc    = req[5];
        if (qty < 1 || qty > 123) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (bc != qty * 2 || len != size_t(6) + bc)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(start) + qty > 0x10000) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        if (dev.strictAddress && !dev.holding.rangeDefined(start, qty))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        for (uint16_t i = 0; i < qty; ++i)
            dev.holding.set(uint16_t(start + i), rd16(req + 6 + i * 2));
        dev.noteMasterWrite(TBL_HOLDING, start, qty, fc, nowMillis());
        o.push(fc); o.push16(start); o.push16(qty);
        break;
    }

    // ------------------------------------------------ 17 идентификация -----
    case FC_REPORT_SERVER_ID: {
        if (len != 1) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        std::string s = dev.serverIdString;
        if (s.size() > 249) s.resize(249);
        o.push(fc);
        o.push(uint8_t(s.size() + 1));
        o.append(reinterpret_cast<const uint8_t*>(s.data()), s.size());
        o.push(dev.runIndicator ? 0xFF : 0x00);
        break;
    }

    // ------------------------------------------ 20 чтение файловых записей --
    case FC_READ_FILE_RECORD: {
        if (len < 2) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint8_t byteCount = req[1];
        if (byteCount < 0x07 || byteCount > 0xF5 || len != size_t(2) + byteCount)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (byteCount % 7 != 0) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);

        o.push(fc);
        o.push(0);                       // длина данных — заполним ниже
        const int nsub = byteCount / 7;
        for (int s = 0; s < nsub; ++s) {
            const uint8_t* p = req + 2 + s * 7;
            if (p[0] != 0x06) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            const uint16_t file = rd16(p + 1);
            const uint16_t rec  = rd16(p + 3);
            const uint16_t rlen = rd16(p + 5);
            if (rec > 0x270F || rlen == 0) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            auto it = dev.fileRecords.find(file);
            if (it == dev.fileRecords.end()) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
            if (size_t(rec) + rlen > it->second.size())
                return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
            if (o.len + 2 + size_t(rlen) * 2 > kMaxPdu)
                return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            o.push(uint8_t(rlen * 2 + 1));
            o.push(0x06);
            for (uint16_t i = 0; i < rlen; ++i) o.push16(it->second[rec + i]);
        }
        o[1] = uint8_t(o.len - 2);
        break;
    }

    // ------------------------------------------ 21 запись файловых записей --
    case FC_WRITE_FILE_RECORD: {
        if (len < 2) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint8_t byteCount = req[1];
        if (byteCount < 0x09 || byteCount > 0xFB || len != size_t(2) + byteCount)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);

        size_t p = 2;
        while (p < len) {
            if (p + 7 > len) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            if (req[p] != 0x06) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            const uint16_t file = rd16(req + p + 1);
            const uint16_t rec  = rd16(req + p + 3);
            const uint16_t rlen = rd16(req + p + 5);
            if (p + 7 + size_t(rlen) * 2 > len) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
            auto& v = dev.fileRecords[file];
            if (v.size() < size_t(rec) + rlen) v.resize(size_t(rec) + rlen, 0);
            for (uint16_t i = 0; i < rlen; ++i) v[rec + i] = rd16(req + p + 7 + i * 2);
            p += 7 + size_t(rlen) * 2;
        }
        o.append(req, len);              // ответ — эхо запроса
        break;
    }

    // -------------------------------------------- 22 запись по маске --------
    case FC_MASK_WRITE_REG: {
        if (len != 7) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t addr = rd16(req + 1);
        const uint16_t am   = rd16(req + 3);
        const uint16_t om   = rd16(req + 5);
        if (dev.strictAddress && !dev.holding.defined(addr))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        const uint16_t cur = dev.holding.get(addr);
        dev.holding.set(addr, uint16_t((cur & am) | (om & uint16_t(~am))));
        dev.noteMasterWrite(TBL_HOLDING, addr, 1, fc, nowMillis());
        o.append(req, 7);
        break;
    }

    // --------------------------------- 23 чтение/запись группы регистров ----
    case FC_RW_MULTI_REGS: {
        if (len < 12) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t rStart = rd16(req + 1);
        const uint16_t rQty   = rd16(req + 3);
        const uint16_t wStart = rd16(req + 5);
        const uint16_t wQty   = rd16(req + 7);
        const uint8_t  wBc    = req[9];
        if (rQty < 1 || rQty > 0x7D || wQty < 1 || wQty > 0x79)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (wBc != wQty * 2 || len != size_t(10) + wBc)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(rStart) + rQty > 0x10000 || uint32_t(wStart) + wQty > 0x10000)
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        if (dev.strictAddress && (!dev.holding.rangeDefined(rStart, rQty) ||
                                  !dev.holding.rangeDefined(wStart, wQty)))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);

        // По стандарту запись выполняется до чтения.
        for (uint16_t i = 0; i < wQty; ++i)
            dev.holding.set(uint16_t(wStart + i), rd16(req + 10 + i * 2));
        dev.noteMasterWrite(TBL_HOLDING, wStart, wQty, fc, nowMillis());

        o.push(fc); o.push(uint8_t(rQty * 2));
        for (uint16_t i = 0; i < rQty; ++i) o.push16(dev.holding.get(uint16_t(rStart + i)));
        break;
    }

    // ------------------------------------------------- 24 чтение очереди ----
    case FC_READ_FIFO_QUEUE: {
        if (len != 3) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        const uint16_t ptr = rd16(req + 1);
        if (dev.strictAddress && !dev.holding.defined(ptr))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        uint16_t cnt = dev.holding.get(ptr);
        if (cnt > 31) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);
        if (uint32_t(ptr) + 1 + cnt > 0x10000) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        if (dev.strictAddress && cnt && !dev.holding.rangeDefined(uint16_t(ptr + 1), cnt))
            return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        o.push(fc);
        o.push16(uint16_t(cnt * 2 + 2));
        o.push16(cnt);
        for (uint16_t i = 0; i < cnt; ++i) o.push16(dev.holding.get(uint16_t(ptr + 1 + i)));
        break;
    }

    // ------------------------------ 43/14 чтение идентификации устройства ---
    case FC_ENCAPSULATED: {
        if (len != 4 || req[1] != 0x0E) return makeExc(dev, fc, EX_ILLEGAL_FUNCTION);
        const uint8_t readCode = req[2];
        const uint8_t objId    = req[3];
        if (readCode < 1 || readCode > 4) return makeExc(dev, fc, EX_ILLEGAL_DATA_VALUE);

        uint8_t first = 0, last = 0;
        if (readCode == 1)      { first = 0x00; last = 0x02; }
        else if (readCode == 2) { first = 0x03; last = 0x7F; }
        else if (readCode == 3) { first = 0x80; last = 0xFF; }
        else                    { first = objId; last = objId; }
        if (readCode != 4 && objId > first) first = objId;

        // Уровень соответствия: 0x81..0x83 = поддерживается поштучный доступ.
        const uint8_t conformity = uint8_t(0x80 | (readCode <= 3 ? readCode : 3));

        o.push(fc); o.push(0x0E); o.push(readCode); o.push(conformity);
        const size_t posMore = o.len;
        o.push(0x00);                 // more follows
        o.push(0x00);                 // next object id
        const size_t posNum = o.len;
        o.push(0x00);                 // number of objects

        uint8_t num = 0, nextId = 0; bool more = false;
        for (auto it = dev.deviceIdent.lower_bound(first);
             it != dev.deviceIdent.end() && it->first <= last; ++it) {
            const std::string& s = it->second;
            const size_t need = 2 + s.size();
            if (o.len + need > kMaxPdu) { more = true; nextId = it->first; break; }
            o.push(it->first);
            o.push(uint8_t(s.size()));
            o.append(reinterpret_cast<const uint8_t*>(s.data()), s.size());
            ++num;
            if (num == 0xFF) { ++it; if (it != dev.deviceIdent.end() && it->first <= last)
                                   { more = true; nextId = it->first; } break; }
        }
        if (readCode == 4 && num == 0) return makeExc(dev, fc, EX_ILLEGAL_DATA_ADDRESS);
        o[posMore]     = more ? 0xFF : 0x00;
        o[posMore + 1] = nextId;
        o[posNum]      = num;
        break;
    }

    default:
        if (broadcast) return makeSilent(dev);
        return makeExc(dev, fc, EX_ILLEGAL_FUNCTION);
    }

    if (broadcast) { r.respond = false; ++dev.counters.serverNoResp; return r; }
    ++dev.txFrames;
    return r;
}

// ============================================================================
//                          Сторона master: сборка запросов
// ============================================================================
namespace req {

bool read(PduBuf& o, uint8_t fc, uint16_t addr, uint16_t qty) {
    if (fc < FC_READ_COILS || fc > FC_READ_INPUT) return false;
    const uint16_t maxQty = (fc <= FC_READ_DISCRETE_INPUTS) ? 2000 : 125;
    if (qty < 1 || qty > maxQty) return false;
    o.clear(); o.push(fc); o.push16(addr); o.push16(qty);
    return true;
}

bool writeSingleCoil(PduBuf& o, uint16_t addr, bool on) {
    o.clear(); o.push(FC_WRITE_SINGLE_COIL); o.push16(addr); o.push16(on ? 0xFF00 : 0x0000);
    return true;
}

bool writeSingleReg(PduBuf& o, uint16_t addr, uint16_t v) {
    o.clear(); o.push(FC_WRITE_SINGLE_REG); o.push16(addr); o.push16(v);
    return true;
}

bool readExceptionStatus(PduBuf& o) { o.clear(); o.push(FC_READ_EXCEPTION_STATUS); return true; }

bool diagnostics(PduBuf& o, uint16_t sub, uint16_t data) {
    o.clear(); o.push(FC_DIAGNOSTICS); o.push16(sub); o.push16(data); return true;
}

bool getCommEventCounter(PduBuf& o) { o.clear(); o.push(FC_GET_COMM_EVENT_CNT); return true; }
bool getCommEventLog(PduBuf& o)     { o.clear(); o.push(FC_GET_COMM_EVENT_LOG); return true; }
bool reportServerId(PduBuf& o)      { o.clear(); o.push(FC_REPORT_SERVER_ID); return true; }

bool writeMultiCoils(PduBuf& o, uint16_t addr, uint16_t qty, const uint8_t* bits) {
    if (qty < 1 || qty > 0x07B0) return false;
    const uint8_t bc = uint8_t((qty + 7) / 8);
    o.clear(); o.push(FC_WRITE_MULTI_COILS); o.push16(addr); o.push16(qty); o.push(bc);
    return o.append(bits, bc);
}

bool writeMultiRegs(PduBuf& o, uint16_t addr, uint16_t qty, const uint16_t* regs) {
    if (qty < 1 || qty > 123) return false;
    o.clear(); o.push(FC_WRITE_MULTI_REGS); o.push16(addr); o.push16(qty); o.push(uint8_t(qty * 2));
    for (uint16_t i = 0; i < qty; ++i) o.push16(regs[i]);
    return true;
}

bool readFileRecord(PduBuf& o, uint16_t file, uint16_t record, uint16_t len) {
    o.clear(); o.push(FC_READ_FILE_RECORD); o.push(7); o.push(0x06);
    o.push16(file); o.push16(record); o.push16(len);
    return true;
}

bool writeFileRecord(PduBuf& o, uint16_t file, uint16_t record, uint16_t len, const uint16_t* data) {
    if (len == 0 || size_t(len) * 2 + 9 > 0xFB) return false;
    o.clear(); o.push(FC_WRITE_FILE_RECORD); o.push(uint8_t(7 + len * 2)); o.push(0x06);
    o.push16(file); o.push16(record); o.push16(len);
    for (uint16_t i = 0; i < len; ++i) o.push16(data[i]);
    return true;
}

bool maskWriteReg(PduBuf& o, uint16_t addr, uint16_t am, uint16_t om) {
    o.clear(); o.push(FC_MASK_WRITE_REG); o.push16(addr); o.push16(am); o.push16(om);
    return true;
}

bool readWriteMultiRegs(PduBuf& o, uint16_t rA, uint16_t rQ,
                        uint16_t wA, uint16_t wQ, const uint16_t* wData) {
    if (rQ < 1 || rQ > 0x7D || wQ < 1 || wQ > 0x79) return false;
    o.clear(); o.push(FC_RW_MULTI_REGS);
    o.push16(rA); o.push16(rQ); o.push16(wA); o.push16(wQ); o.push(uint8_t(wQ * 2));
    for (uint16_t i = 0; i < wQ; ++i) o.push16(wData[i]);
    return true;
}

bool readFifoQueue(PduBuf& o, uint16_t ptr) {
    o.clear(); o.push(FC_READ_FIFO_QUEUE); o.push16(ptr); return true;
}

bool readDeviceIdent(PduBuf& o, uint8_t readCode, uint8_t objectId) {
    o.clear(); o.push(FC_ENCAPSULATED); o.push(0x0E); o.push(readCode); o.push(objectId);
    return true;
}

}  // namespace req

// ============================================================================
//                          Сторона master: разбор ответа
// ============================================================================
RespInfo parseResponse(const uint8_t* resp, size_t len, const uint8_t* request, size_t reqLen) {
    RespInfo r;
    if (len < 2) { r.error = "Ответ короче двух байт"; return r; }
    r.fc = resp[0];

    if (reqLen >= 1 && (r.fc & 0x7F) != request[0]) {
        r.error = "Код функции в ответе не совпадает с запросом";
        return r;
    }
    if (r.fc & 0x80) {
        r.exception = resp[1];
        r.fc = uint8_t(r.fc & 0x7F);
        r.error = excName(r.exception);
        return r;
    }

    switch (r.fc) {
    case FC_READ_COILS:
    case FC_READ_DISCRETE_INPUTS:
    case FC_READ_HOLDING:
    case FC_READ_INPUT:
    case FC_RW_MULTI_REGS: {
        const uint8_t bc = resp[1];
        if (len != size_t(2) + bc) { r.error = "Неверная длина ответа"; return r; }
        r.data = resp + 2; r.dataLen = bc;
        if (reqLen >= 5) {
            const uint16_t qty = (r.fc == FC_RW_MULTI_REGS) ? rd16(request + 3) : rd16(request + 3);
            const uint16_t expect = (r.fc == FC_READ_COILS || r.fc == FC_READ_DISCRETE_INPUTS)
                                        ? uint16_t((qty + 7) / 8) : uint16_t(qty * 2);
            if (bc != expect) { r.error = "Число байт не соответствует запросу"; return r; }
            r.count = qty;
        }
        break;
    }
    case FC_WRITE_SINGLE_COIL:
    case FC_WRITE_SINGLE_REG:
    case FC_WRITE_MULTI_COILS:
    case FC_WRITE_MULTI_REGS: {
        if (len != 5) { r.error = "Неверная длина подтверждения"; return r; }
        if (reqLen >= 5 && (rd16(resp + 1) != rd16(request + 1) || rd16(resp + 3) != rd16(request + 3))) {
            r.error = "Подтверждение не совпадает с запросом"; return r;
        }
        r.data = resp + 1; r.dataLen = 4;
        break;
    }
    case FC_MASK_WRITE_REG: {
        if (len != 7) { r.error = "Неверная длина подтверждения"; return r; }
        r.data = resp + 1; r.dataLen = 6;
        break;
    }
    case FC_READ_EXCEPTION_STATUS:
        if (len != 2) { r.error = "Неверная длина ответа"; return r; }
        r.data = resp + 1; r.dataLen = 1;
        break;
    case FC_DIAGNOSTICS:
        if (len != 5) { r.error = "Неверная длина ответа"; return r; }
        r.data = resp + 1; r.dataLen = 4;
        break;
    case FC_GET_COMM_EVENT_CNT:
        if (len != 5) { r.error = "Неверная длина ответа"; return r; }
        r.data = resp + 1; r.dataLen = 4;
        break;
    case FC_GET_COMM_EVENT_LOG:
    case FC_REPORT_SERVER_ID:
    case FC_READ_FILE_RECORD: {
        const uint8_t bc = resp[1];
        if (len != size_t(2) + bc) { r.error = "Неверная длина ответа"; return r; }
        r.data = resp + 2; r.dataLen = bc;
        break;
    }
    case FC_WRITE_FILE_RECORD:
        r.data = resp + 1; r.dataLen = uint16_t(len - 1);
        break;
    case FC_READ_FIFO_QUEUE: {
        if (len < 5) { r.error = "Неверная длина ответа"; return r; }
        const uint16_t bc = rd16(resp + 1);
        if (len != size_t(3) + bc) { r.error = "Неверная длина ответа"; return r; }
        r.count = rd16(resp + 3);
        r.data = resp + 5; r.dataLen = uint16_t(bc >= 2 ? bc - 2 : 0);
        break;
    }
    case FC_ENCAPSULATED:
        if (len < 8) { r.error = "Неверная длина ответа MEI"; return r; }
        r.data = resp + 1; r.dataLen = uint16_t(len - 1);
        break;
    default:
        r.data = resp + 1; r.dataLen = uint16_t(len - 1);
        break;
    }

    r.ok = true;
    return r;
}

void unpackBits(const uint8_t* data, uint16_t qty, bool* out) {
    for (uint16_t i = 0; i < qty; ++i) out[i] = ((data[i >> 3] >> (i & 7)) & 1u) != 0;
}

uint16_t packBits(const bool* in, uint16_t qty, uint8_t* out) {
    const uint16_t bc = uint16_t((qty + 7) / 8);
    for (uint16_t i = 0; i < bc; ++i) out[i] = 0;
    for (uint16_t i = 0; i < qty; ++i)
        if (in[i]) out[i >> 3] |= uint8_t(1u << (i & 7));
    return bc;
}

}  // namespace mb
