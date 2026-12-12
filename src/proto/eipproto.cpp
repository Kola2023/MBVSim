// Реализация сессий EtherNet/IP. Что реализовано и чего нет — в eipproto.h.
#include "eipproto.h"

#include "../core/datamodel.h"
#include "../core/eippoint.h"
#include "../core/traffic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mb {

using namespace eip;

namespace {

// Сколько ждать ответы на широковещательный ListIdentity.
constexpr uint32_t kScanWaitMs = 3000;

std::string u(unsigned v) { return std::to_string(v); }

void put16v(Bytes& o, uint16_t v) {
    o.push_back(uint8_t(v));
    o.push_back(uint8_t(v >> 8));
}
void put32v(Bytes& o, uint32_t v) {
    o.push_back(uint8_t(v));
    o.push_back(uint8_t(v >> 8));
    o.push_back(uint8_t(v >> 16));
    o.push_back(uint8_t(v >> 24));
}

}  // namespace

// ================================================================= общее =====
void EipSession::note(const std::string& text, uint16_t flags) {
    ctx_.log.addNote(ctx_.cfg.id, (flags & TF_LINK_ERROR) ? DIR_ERR : DIR_INFO, text.c_str(),
                     flags);
}

void EipSession::logPacket(uint8_t dir, const uint8_t* p, size_t n, uint16_t flags) {
    const std::string text = (dir == DIR_TX ? "→ " : "← ") + packetText(p, n);
    ctx_.log.add(ctx_.cfg.id, dir, ctx_.cfg.mode, ctx_.cfg.role, p, n, uint16_t(flags | TF_IEC),
                 0, 0, 0, text.c_str());
}

std::vector<SlaveDevice*> EipSession::linkDevices() {
    std::vector<SlaveDevice*> out;
    for (auto& d : ctx_.proj.devices) {
        if (!d->enabled) continue;
        if (d->linkId != -1 && d->linkId != ctx_.cfg.id) continue;
        out.push_back(d.get());
    }
    return out;
}

bool EipSession::sendPacket(const Bytes& pkt, uint16_t flags) {
    if (!ch_) return false;
    if (ch_->write(pkt.data(), int(pkt.size())) != int(pkt.size())) {
        note(std::string("Не удалось передать: ") + ch_->lastError(), TF_LINK_ERROR);
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    logPacket(DIR_TX, pkt.data(), pkt.size(), flags);
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    return true;
}

int EipSession::readPacket(int timeoutMs, Header& h, Bytes& data) {
    const uint64_t deadline = nowMicros() + uint64_t(timeoutMs) * 1000ull;
    for (;;) {
        if (rx_.size() >= HEADER_SIZE) {
            if (!parseHeader(rx_.data(), rx_.size(), h)) return CH_ERROR;
            const size_t need = HEADER_SIZE + size_t(h.length);
            if (rx_.size() >= need) {
                data.assign(rx_.begin() + long(HEADER_SIZE), rx_.begin() + long(need));
                logPacket(DIR_RX, rx_.data(), need, 0);
                ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
                rx_.erase(rx_.begin(), rx_.begin() + long(need));
                return 1;
            }
        }
        const uint64_t now = nowMicros();
        if (now >= deadline) return CH_TIMEOUT;
        int ms = int((deadline - now) / 1000);
        if (ms < 1) ms = 1;
        uint8_t buf[2048];
        const int n = ch_->read(buf, int(sizeof(buf)), ms);
        if (n == CH_CANCEL) return CH_CANCEL;
        if (n == CH_ERROR) return CH_ERROR;
        if (n <= 0) continue;                       // 0 и -2 — просто тишина
        rx_.insert(rx_.end(), buf, buf + n);
        // Заголовок врать не может: длина — 16 бит, значит пакет не больше 64 КиБ.
        if (rx_.size() > 4u * 65536u) {
            note("В потоке больше 256 КиБ без целого пакета — закрываем соединение",
                 TF_LEN_ERROR | TF_LINK_ERROR);
            return CH_ERROR;
        }
    }
}

Identity EipSession::identityOf(const SlaveDevice& d) const {
    Identity id;
    {
        std::lock_guard g(d.mtx);
        id.vendor      = d.eipnet.id.vendor;
        id.deviceType  = d.eipnet.id.deviceType;
        id.productCode = d.eipnet.id.productCode;
        id.major       = d.eipnet.id.major;
        id.minor       = d.eipnet.id.minor;
        id.status      = d.eipnet.id.status;
        id.serial      = d.eipnet.id.serial;
        id.product     = d.eipnet.id.product;
        id.state       = d.eipnet.id.state;
    }
    // Свой IP-адрес программе неизвестен: у сервера в настройках стоит
    // интерфейс, и это может быть 0.0.0.0. Что известно — то и пишем.
    uint32_t ip = 0;
    parseIpv4(ctx_.cfg.net.host, ip);
    if (ip == 0xFFFFFFFFu) ip = 0;
    id.ip   = ip;
    id.port = ctx_.cfg.net.port;
    return id;
}

// ================================================================ адаптер ====
SlaveDevice* EipSession::deviceForSlot(int slot) {
    const auto ds = linkDevices();
    if (ds.empty()) return nullptr;
    if (slot >= 0)
        for (SlaveDevice* d : ds) {
            std::lock_guard g(d->mtx);
            if (int(d->eipnet.slot) == slot) return d;
        }
    return ds.front();
}

void EipSession::udpIdentityOpen() {
    if (udpTried_ || !ctx_.cfg.eip.udpIdentity) return;
    udpTried_ = true;
    std::string err;
    // Порт тот же, что у TCP: это разные протоколы, и занять его можно. Если
    // порт уже держит другое соединение этого же канала — просто не отвечаем
    // по UDP: обмен по TCP от этого не страдает.
    udp_.bindOn(ctx_.cfg.net.host, ctx_.cfg.net.port, err);
}

void EipSession::udpIdentityService() {
    if (!udp_.valid()) return;
    uint8_t buf[600];
    UdpPeer from;
    for (int guard = 0; guard < 8; ++guard) {
        const int n = udp_.recvFrom(buf, int(sizeof(buf)), 0, from);
        if (n <= 0) return;
        Header h;
        if (!parseHeader(buf, size_t(n), h)) continue;
        SlaveDevice* d = deviceForSlot(-1);
        if (!d) continue;
        Bytes out;
        if (h.command == CMD_LIST_IDENTITY) {
            out = reply(h, listIdentityData(identityOf(*d)));
        } else if (h.command == CMD_LIST_SERVICES) {
            out = reply(h, listServicesData());
        } else if (h.command == CMD_LIST_INTERFACES) {
            Bytes empty;
            empty.push_back(0);
            empty.push_back(0);
            out = reply(h, empty);
        } else {
            // По UDP остальные команды игнорируются — как у OpENer.
            continue;
        }
        udp_.sendTo(out.data(), int(out.size()), from);
        logPacket(DIR_RX, buf, size_t(n), TF_BROADCAST);
        logPacket(DIR_TX, out.data(), out.size(), TF_BROADCAST);
    }
}

void EipSession::onCommand(const Header& h, const Bytes& data) {
    switch (h.command) {
        case CMD_NOP:
            return;                                  // ответа не требует

        case CMD_LIST_IDENTITY: {
            SlaveDevice* d = deviceForSlot(-1);
            if (!d) return;
            sendPacket(reply(h, listIdentityData(identityOf(*d))));
            return;
        }
        case CMD_LIST_SERVICES:
            sendPacket(reply(h, listServicesData()));
            return;
        case CMD_LIST_INTERFACES: {
            // Содержимое элемента ListInterfaces в открытых источниках не
            // подтверждено, поэтому отдаём пустой список — так же делает OpENer.
            Bytes empty;
            empty.push_back(0);
            empty.push_back(0);
            sendPacket(reply(h, empty));
            return;
        }
        case CMD_REGISTER_SESSION: {
            uint16_t ver = 0, flags = 0;
            if (!parseRegisterSession(data.data(), data.size(), ver, flags)) {
                sendPacket(reply(h, Bytes{}, ENCAP_BAD_LENGTH));
                return;
            }
            if (ver != PROTOCOL_VERSION || flags != 0) {
                note("RegisterSession с версией " + u(ver) + " — отвечаем отказом", TF_LEN_ERROR);
                sendPacket(reply(h, data, ENCAP_BAD_VERSION));
                return;
            }
            if (srvSession_) {
                // Повторная регистрация на том же соединении — ошибка.
                sendPacket(reply(h, data, ENCAP_BAD_COMMAND));
                return;
            }
            // Описатель — любое ненулевое число, лишь бы различалось между
            // соединениями: привязываем к времени.
            srvSession_ = uint32_t(nowMicros() & 0x7FFFFFFFu) | 1u;
            sendPacket(packet(h.command, srvSession_, data, h.context));
            note("Сессия зарегистрирована, описатель 0x" + [&] {
                char b[16];
                std::snprintf(b, sizeof(b), "%08X", unsigned(srvSession_));
                return std::string(b);
            }());
            return;
        }
        case CMD_UNREGISTER_SESSION:
            srvSession_ = 0;
            note("Сессия закрыта по UnRegisterSession");
            if (ch_) ch_->close();
            return;

        case CMD_SEND_RR_DATA: {
            if (!srvSession_ || h.session != srvSession_) {
                sendPacket(reply(h, Bytes{}, ENCAP_BAD_SESSION));
                return;
            }
            Bytes cip;
            if (!parseSendRRData(data.data(), data.size(), cip)) {
                sendPacket(reply(h, Bytes{}, ENCAP_BAD_DATA));
                return;
            }
            const Bytes resp = serveCip(cip, nullptr, 0);
            sendPacket(reply(h, sendRRData(resp, 0)));
            return;
        }
        case CMD_SEND_UNIT_DATA:
            // Соединений класса 3 мы не открываем (Forward_Open не реализован),
            // значит присланный описатель соединения нам не принадлежит.
            note("SendUnitData без открытого соединения — отвечаем отказом", TF_LEN_ERROR);
            sendPacket(reply(h, Bytes{}, ENCAP_BAD_DATA));
            return;

        default:
            note("Команда инкапсуляции 0x" + [&] {
                char b[8];
                std::snprintf(b, sizeof(b), "%04X", unsigned(h.command));
                return std::string(b);
            }() + " не поддерживается", TF_LEN_ERROR);
            sendPacket(reply(h, Bytes{}, ENCAP_BAD_COMMAND));
            return;
    }
}

Bytes EipSession::serveCip(const Bytes& cip, SlaveDevice* dev, int depth) {
    Request q;
    if (!decRequest(cip.data(), cip.size(), q))
        return response(cip.empty() ? 0 : uint8_t(cip[0] & 0x7F), ST_NOT_ENOUGH_DATA);
    return serveRequest(q, dev, depth);
}

Bytes EipSession::serveRequest(const Request& q, SlaveDevice* dev, int depth) {
    Path path;
    const bool pathOk = parsePath(q.path.data(), q.path.size(), path);

    // Unconnected_Send: развернуть вложенный запрос и выполнить его. Маршрут
    // «плата, слот» выбирает устройство — так выглядит шасси с процессорами.
    if (q.service == SVC_UNCONN_SEND && pathOk && path.hasClass && path.cls == CLASS_CONN_MGR &&
        depth < 2) {
        Bytes emb, route;
        if (!parseUnconnectedSend(q.data.data(), q.data.size(), emb, route))
            return response(q.service, ST_NOT_ENOUGH_DATA);
        int slot = -1;
        if (route.size() >= 2 && (route[0] & 0xE0) == SEG_PORT && (route[0] & 0x0F) == 1)
            slot = route[1];
        SlaveDevice* target = deviceForSlot(slot);
        if (!target) return response(q.service, ST_PATH_UNKNOWN);
        return serveCip(emb, target, depth + 1);
    }

    // Multiple_Service_Packet: выполнить встроенные запросы по порядку.
    if (q.service == SVC_MULTIPLE && pathOk && path.hasClass && path.cls == CLASS_MSG_ROUTER &&
        depth < 2) {
        std::vector<Bytes> parts;
        if (!parseMultiple(q.data.data(), q.data.size(), parts))
            return response(q.service, ST_NOT_ENOUGH_DATA);
        std::vector<Bytes> answers;
        answers.reserve(parts.size());
        for (const Bytes& part : parts) answers.push_back(serveCip(part, dev, depth + 1));
        return response(q.service, ST_OK, multipleData(answers));
    }

    SlaveDevice* d = dev ? dev : deviceForSlot(-1);
    if (!d) return response(q.service, ST_PATH_UNKNOWN);
    if (!pathOk) return response(q.service, ST_PATH_SEGMENT_ERROR);

    if (!path.tag.empty()) {
        Bytes out;
        const uint8_t st = serveTag(*d, q, path, out);
        return response(q.service, st, out);
    }
    if (!path.hasClass) return response(q.service, ST_PATH_SIZE_INVALID);

    switch (q.service) {
        case SVC_GET_ATTR: {
            if (!path.hasAttribute) return response(q.service, ST_PATH_SEGMENT_ERROR);
            Bytes out;
            const uint8_t st = getAttr(*d, path, out);
            return response(q.service, st, out);
        }
        case SVC_SET_ATTR: {
            if (!path.hasAttribute) return response(q.service, ST_PATH_SEGMENT_ERROR);
            const uint8_t st = setAttr(*d, path, q.data.data(), q.data.size());
            return response(q.service, st);
        }
        case SVC_GET_ATTR_ALL: {
            const uint32_t inst = path.hasInstance ? path.instance : 1;
            Bytes out;
            if (inst == 0) {
                for (uint16_t a = 1; a <= 7; ++a) {
                    Bytes one;
                    if (classAttr(*d, uint16_t(path.cls), a, one) == ST_OK)
                        out.insert(out.end(), one.begin(), one.end());
                }
                return response(q.service, ST_OK, out);
            }
            if (path.cls == CLASS_IDENTITY) {
                const Identity id = identityOf(*d);
                put16v(out, id.vendor);
                put16v(out, id.deviceType);
                put16v(out, id.productCode);
                out.push_back(id.major);
                out.push_back(id.minor);
                put16v(out, id.status);
                put32v(out, id.serial);
                encShortString(out, id.product);
                return response(q.service, ST_OK, out);
            }
            // Прочие классы: все атрибуты, какие заданы точками, по возрастанию.
            std::lock_guard g(d->mtx);
            const std::vector<uint16_t> attrs = eipAttrsOf(d->eipPoints, uint16_t(path.cls), inst);
            if (attrs.empty()) return response(q.service, ST_PATH_UNKNOWN);
            for (uint16_t a : attrs) eipEncodeAttr(*d, d->eipPoints, uint16_t(path.cls), inst, a, out);
            return response(q.service, ST_OK, out);
        }
        case SVC_GET_ATTR_LIST: {
            std::vector<uint16_t> want;
            if (!parseAttrListData(q.data.data(), q.data.size(), want))
                return response(q.service, ST_NOT_ENOUGH_DATA);
            std::vector<AttrResult> res;
            for (uint16_t a : want) {
                AttrResult r;
                r.attr = a;
                Path one = path;
                one.hasAttribute = true;
                one.attribute = a;
                r.status = getAttr(*d, one, r.value);
                if (r.status != ST_OK) r.value.clear();
                res.push_back(r);
            }
            return response(q.service, ST_OK, attrListReply(res));
        }
        case SVC_GET_INST_ATTRS: {
            // Список тегов: отдаём свои точки-теги так же, как их отдал бы
            // контроллер Logix. Поддержан ровно тот набор атрибутов, который
            // сами и спрашиваем, — имя и слово типа.
            if (path.cls != CLASS_SYMBOL) return response(q.service, ST_SERVICE_NOT_SUPPORTED);
            std::vector<uint16_t> want;
            if (!parseAttrListData(q.data.data(), q.data.size(), want))
                return response(q.service, ST_NOT_ENOUGH_DATA);
            if (want.size() != 2 || want[0] != 1 || want[1] != 2)
                return response(q.service, ST_INVALID_PARAMETER);
            const uint32_t from = path.hasInstance ? path.instance : 0;
            Bytes out;
            std::lock_guard g(d->mtx);
            for (size_t i = 0; i < d->eipPoints.size(); ++i) {
                const EipPoint& p = d->eipPoints.at(i);
                if (p.kind != EIP_TAG) continue;
                const uint32_t inst = uint32_t(i) + 1;
                if (inst < from) continue;
                // Битовые точки одного тега дают одну запись.
                bool first = true;
                for (size_t k = 0; k < i; ++k)
                    if (d->eipPoints.at(k).kind == EIP_TAG && d->eipPoints.at(k).name == p.name)
                        first = false;
                if (!first) continue;
                put32v(out, inst);
                put16v(out, uint16_t(p.name.size()));
                out.insert(out.end(), p.name.begin(), p.name.end());
                put16v(out, uint16_t(p.type & 0x00FF));
            }
            return response(q.service, ST_OK, out);
        }
        case SVC_RESET:
            if (path.cls == CLASS_IDENTITY) {
                note("Получен Reset объекта Identity — отвечаем успехом, "
                     "перезапускать нам нечего");
                return response(q.service, ST_OK);
            }
            return response(q.service, ST_SERVICE_NOT_SUPPORTED);
        default:
            return response(q.service, ST_SERVICE_NOT_SUPPORTED);
    }
}

uint8_t EipSession::classAttr(const SlaveDevice& d, uint16_t cls, uint16_t attr, Bytes& out) {
    uint16_t maxInst = 1, count = 1;
    if (cls == CLASS_ASSEMBLY) {
        std::lock_guard g(d.mtx);
        maxInst = 0;
        count = uint16_t(d.eipAssemblies.size());
        for (const EipAssembly& a : d.eipAssemblies)
            if (a.instance > maxInst) maxInst = a.instance;
    } else if (cls != CLASS_IDENTITY && cls != CLASS_MSG_ROUTER && cls != CLASS_CONN_MGR &&
               cls != CLASS_TCPIP && cls != CLASS_ETH_LINK) {
        std::lock_guard g(d.mtx);
        maxInst = 0;
        count = 0;
        for (size_t i = 0; i < d.eipPoints.size(); ++i) {
            const EipPoint& p = d.eipPoints.at(i);
            if (p.kind != EIP_ATTR || p.cls != cls) continue;
            if (p.instance > maxInst) maxInst = uint16_t(p.instance);
        }
        count = maxInst;
    }
    switch (attr) {
        case CLSATTR_REVISION:       put16v(out, 1); return ST_OK;
        case CLSATTR_MAX_INSTANCE:   put16v(out, maxInst); return ST_OK;
        case CLSATTR_NUM_INSTANCES:  put16v(out, count); return ST_OK;
        case CLSATTR_OPT_ATTRS:      put16v(out, 0); return ST_OK;
        case CLSATTR_OPT_SERVICES:   put16v(out, 0); return ST_OK;
        case CLSATTR_MAX_CLASS_ATTR: put16v(out, 7); return ST_OK;
        case CLSATTR_MAX_INST_ATTR:  put16v(out, cls == CLASS_IDENTITY ? 7 : 4); return ST_OK;
        default: return ST_ATTR_NOT_SUPPORTED;
    }
}

uint8_t EipSession::getAttr(SlaveDevice& d, const Path& path, Bytes& out) {
    const uint16_t cls = uint16_t(path.cls);
    const uint32_t inst = path.hasInstance ? path.instance : 1;
    const uint16_t attr = uint16_t(path.attribute);
    if (inst == 0) return classAttr(d, cls, attr, out);

    switch (cls) {
        case CLASS_IDENTITY: {
            if (inst != 1) return ST_PATH_UNKNOWN;
            const Identity id = identityOf(d);
            switch (attr) {
                case IDENT_VENDOR:       put16v(out, id.vendor); return ST_OK;
                case IDENT_DEVICE_TYPE:  put16v(out, id.deviceType); return ST_OK;
                case IDENT_PRODUCT_CODE: put16v(out, id.productCode); return ST_OK;
                case IDENT_REVISION:     out.push_back(id.major); out.push_back(id.minor); return ST_OK;
                case IDENT_STATUS:       put16v(out, id.status); return ST_OK;
                case IDENT_SERIAL:       put32v(out, id.serial); return ST_OK;
                case IDENT_PRODUCT_NAME: encShortString(out, id.product); return ST_OK;
                // Атрибут 8 (State) как атрибут Get_Attribute_Single в открытых
                // источниках не подтверждён — он есть только в ListIdentity.
                default: return ST_ATTR_NOT_SUPPORTED;
            }
        }
        case CLASS_MSG_ROUTER:
        case CLASS_CONN_MGR:
            // Атрибутов экземпляра у этих объектов мы не объявляем.
            return inst == 1 ? ST_ATTR_NOT_SUPPORTED : ST_PATH_UNKNOWN;

        case CLASS_ASSEMBLY: {
            std::lock_guard g(d.mtx);
            const int ai = eipFindAssembly(d.eipAssemblies, uint16_t(inst));
            if (ai < 0) return ST_PATH_UNKNOWN;
            const EipAssembly& a = d.eipAssemblies[size_t(ai)];
            if (attr == ASM_DATA) {
                eipAssemblyData(d, d.eipPoints, a, out);
                return ST_OK;
            }
            if (attr == ASM_SIZE) {
                put16v(out, a.size);
                return ST_OK;
            }
            return ST_ATTR_NOT_SUPPORTED;
        }
        case CLASS_TCPIP: {
            if (inst != 1) return ST_PATH_UNKNOWN;
            switch (attr) {
                case 1: put32v(out, 0); return ST_OK;          // Status
                case 2: put32v(out, 0); return ST_OK;          // Configuration capability
                case 3: put32v(out, 0); return ST_OK;          // Configuration control
                case 6: {                                      // Host name
                    std::string name;
                    { std::lock_guard g(d.mtx); name = d.name; }
                    encString(out, name);
                    return ST_OK;
                }
                case 13: put16v(out, ctx_.cfg.eip.inactivityS); return ST_OK;
                default: return ST_ATTR_NOT_SUPPORTED;
            }
        }
        case CLASS_ETH_LINK: {
            if (inst != 1) return ST_PATH_UNKNOWN;
            switch (attr) {
                case 1: put32v(out, 0); return ST_OK;          // скорость нам неизвестна
                case 2: put32v(out, 0); return ST_OK;          // смысл битов не подтверждён
                case 3: out.insert(out.end(), 6, 0); return ST_OK;   // MAC нам неизвестен
                case 7: out.push_back(0); return ST_OK;        // тип интерфейса: неизвестен
                default: return ST_ATTR_NOT_SUPPORTED;
            }
        }
        default: {
            std::lock_guard g(d.mtx);
            if (eipEncodeAttr(d, d.eipPoints, cls, inst, attr, out)) return ST_OK;
            return eipAttrsOf(d.eipPoints, cls, inst).empty() ? ST_PATH_UNKNOWN
                                                             : ST_ATTR_NOT_SUPPORTED;
        }
    }
}

uint8_t EipSession::setAttr(SlaveDevice& d, const Path& path, const uint8_t* p, size_t n) {
    const uint16_t cls = uint16_t(path.cls);
    const uint32_t inst = path.hasInstance ? path.instance : 1;
    const uint16_t attr = uint16_t(path.attribute);
    if (inst == 0) return ST_ATTR_NOT_SETTABLE;

    if (cls == CLASS_ASSEMBLY) {
        std::lock_guard g(d.mtx);
        const int ai = eipFindAssembly(d.eipAssemblies, uint16_t(inst));
        if (ai < 0) return ST_PATH_UNKNOWN;
        const EipAssembly a = d.eipAssemblies[size_t(ai)];
        if (attr != ASM_DATA) return attr == ASM_SIZE ? ST_ATTR_NOT_SETTABLE : ST_ATTR_NOT_SUPPORTED;
        if (!a.writable) return ST_ATTR_NOT_SETTABLE;
        if (n < a.size) return ST_NOT_ENOUGH_DATA;
        if (n > a.size) return ST_TOO_MUCH_DATA;
        eipAssemblyStore(d, d.eipPoints, a, p, n, nowMicros());
        return ST_OK;
    }
    if (cls == CLASS_IDENTITY || cls == CLASS_MSG_ROUTER || cls == CLASS_CONN_MGR ||
        cls == CLASS_TCPIP || cls == CLASS_ETH_LINK)
        return ST_ATTR_NOT_SETTABLE;

    std::lock_guard g(d.mtx);
    Bytes cur;
    if (!eipEncodeAttr(d, d.eipPoints, cls, inst, attr, cur))
        return eipAttrsOf(d.eipPoints, cls, inst).empty() ? ST_PATH_UNKNOWN
                                                          : ST_ATTR_NOT_SUPPORTED;
    if (n < cur.size()) return ST_NOT_ENOUGH_DATA;
    if (n > cur.size()) return ST_TOO_MUCH_DATA;
    if (!eipDecodeAttr(d, d.eipPoints, cls, inst, attr, p, n, nowMicros(), true))
        return ST_ATTR_NOT_SETTABLE;
    return ST_OK;
}

uint8_t EipSession::serveTag(SlaveDevice& d, const Request& q, const Path& path, Bytes& out) {
    std::lock_guard g(d.mtx);
    Bytes cur;
    uint16_t type = 0;
    if (!eipEncodeTag(d, d.eipPoints, path.tag, cur, &type)) return ST_PATH_UNKNOWN;

    switch (q.service) {
        case SVC_READ_TAG:
        case SVC_READ_TAG_FRAG: {
            if (q.data.size() < 2) return ST_NOT_ENOUGH_DATA;
            const unsigned elems = unsigned(q.data[0]) | (unsigned(q.data[1]) << 8);
            if (elems != 1) return ST_INVALID_PARAMETER;      // массивы не объявляем
            if (q.service == SVC_READ_TAG_FRAG) {
                if (q.data.size() < 6) return ST_NOT_ENOUGH_DATA;
                for (int i = 2; i < 6; ++i)
                    if (q.data[size_t(i)]) return ST_INVALID_PARAMETER;   // смещение не нулевое
            }
            encTypeHeader(out, type, 0);
            out.insert(out.end(), cur.begin(), cur.end());
            return ST_OK;
        }
        case SVC_WRITE_TAG: {
            if (q.data.size() < 4) return ST_NOT_ENOUGH_DATA;
            const uint16_t got = uint16_t(unsigned(q.data[0]) | (unsigned(q.data[1]) << 8));
            size_t off = 2;
            if (got == T_STRUCT) off = 4;
            if (q.data.size() < off + 2) return ST_NOT_ENOUGH_DATA;
            if (got != type) return ST_INVALID_ATTR_VALUE;    // тип не тот
            const unsigned elems = unsigned(q.data[off]) | (unsigned(q.data[off + 1]) << 8);
            off += 2;
            if (elems != 1) return ST_INVALID_PARAMETER;
            const size_t have = q.data.size() - off;
            if (have < cur.size()) return ST_NOT_ENOUGH_DATA;
            if (have > cur.size()) return ST_TOO_MUCH_DATA;
            if (!eipDecodeTag(d, d.eipPoints, path.tag, q.data.data() + off, have, nowMicros(),
                              true))
                return ST_ATTR_NOT_SETTABLE;
            return ST_OK;
        }
        case SVC_READ_MOD_WRITE: {
            if (q.data.size() < 2) return ST_NOT_ENOUGH_DATA;
            const size_t msz = size_t(q.data[0]) | (size_t(q.data[1]) << 8);
            if (msz == 0 || q.data.size() < 2 + 2 * msz) return ST_NOT_ENOUGH_DATA;
            if (msz != cur.size()) return ST_INVALID_PARAMETER;
            Bytes next = cur;
            for (size_t i = 0; i < msz; ++i) {
                const uint8_t orM = q.data[2 + i];
                const uint8_t andM = q.data[2 + msz + i];
                next[i] = uint8_t((next[i] | orM) & andM);
            }
            if (!eipDecodeTag(d, d.eipPoints, path.tag, next.data(), next.size(), nowMicros(),
                              true))
                return ST_ATTR_NOT_SETTABLE;
            return ST_OK;
        }
        default:
            return ST_SERVICE_NOT_SUPPORTED;
    }
}

void EipSession::serverLoop() {
    lastRxUs_ = nowMicros();
    udpIdentityOpen();
    note(std::string("Адаптер EtherNet/IP готов: ") + ch_->peer());
    while (!stop() && ch_->alive()) {
        Header h;
        Bytes data;
        const int r = readPacket(100, h, data);
        if (r == CH_CANCEL) break;
        if (r == CH_ERROR) {
            if (ch_->errorIsFatal()) break;
        } else if (r > 0) {
            lastRxUs_ = nowMicros();
            onCommand(h, data);
        }
        udpIdentityService();
        const uint16_t t = ctx_.cfg.eip.inactivityS;
        if (t && nowMicros() - lastRxUs_ > uint64_t(t) * 1000000ull) {
            note("Сессия молчала " + u(t) + " с — закрываем соединение");
            break;
        }
    }
    udp_.close();
}

// ================================================================= сканер ====
bool EipSession::openSession() {
    uint8_t ctx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const Bytes pkt = packet(CMD_REGISTER_SESSION, 0, registerSessionData(), ctx);
    if (!sendPacket(pkt)) return false;
    const int timeout = int(ctx_.cfg.responseTimeoutMs ? ctx_.cfg.responseTimeoutMs : 1000);
    for (;;) {
        Header h;
        Bytes data;
        const int r = readPacket(timeout, h, data);
        if (r == CH_CANCEL) return false;
        if (r == CH_ERROR) {
            note("Соединение разорвано при регистрации сессии", TF_LINK_ERROR);
            return false;
        }
        if (r == CH_TIMEOUT) {
            note("Прибор не ответил на RegisterSession", TF_TIMEOUT);
            ctx_.stats.errTimeout.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (h.command != CMD_REGISTER_SESSION) continue;
        if (h.status != ENCAP_OK) {
            note("RegisterSession отклонён: " + encapStatusText(h.status), TF_LINK_ERROR);
            return false;
        }
        if (!h.session) {
            note("Прибор вернул нулевой описатель сессии", TF_LINK_ERROR);
            return false;
        }
        session_ = h.session;
        char b[16];
        std::snprintf(b, sizeof(b), "%08X", unsigned(session_));
        note(std::string("Сессия открыта, описатель 0x") + b);
        return true;
    }
}

void EipSession::closeSession() {
    if (!session_ || !ch_ || !ch_->alive()) return;
    uint8_t ctx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    sendPacket(packet(CMD_UNREGISTER_SESSION, session_, Bytes{}, ctx));
    session_ = 0;
}

Bytes EipSession::routed(const SlaveDevice& d, const Bytes& cip) {
    bool useRoute = false;
    uint8_t slot = 0;
    {
        std::lock_guard g(d.mtx);
        useRoute = d.eipnet.useRoute || ctx_.cfg.eip.useRoute;
        slot = d.eipnet.slot;
    }
    if (!useRoute) return cip;
    return unconnectedSend(cip, routeBackplane(slot));
}

bool EipSession::transact(const SlaveDevice& d, const Bytes& cip, Response& resp, std::string& why,
                          bool& fatal) {
    fatal = false;
    why.clear();
    uint8_t ctx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const uint64_t c = ctxCounter_++;
    for (int i = 0; i < 8; ++i) ctx[i] = uint8_t(c >> (8 * i));
    const uint16_t tmo = uint16_t(ctx_.cfg.responseTimeoutMs / 1000 + 1);
    const Bytes pkt = packet(CMD_SEND_RR_DATA, session_, sendRRData(routed(d, cip), tmo), ctx);
    if (!sendPacket(pkt)) {
        fatal = true;
        why = "передача не удалась";
        return false;
    }
    const uint64_t t0 = nowMicros();
    const int timeout = int(ctx_.cfg.responseTimeoutMs ? ctx_.cfg.responseTimeoutMs : 1000);
    for (;;) {
        Header h;
        Bytes data;
        const int r = readPacket(timeout, h, data);
        if (r == CH_CANCEL) { fatal = true; why = "канал остановлен"; return false; }
        if (r == CH_ERROR)  { fatal = true; why = "соединение разорвано"; return false; }
        if (r == CH_TIMEOUT) {
            why = "прибор не ответил";
            ctx_.stats.errTimeout.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (h.command != CMD_SEND_RR_DATA) continue;
        if (std::memcmp(h.context, ctx, 8) != 0) continue;   // опоздавший ответ
        if (h.status != ENCAP_OK) {
            why = encapStatusText(h.status);
            if (h.status == ENCAP_BAD_SESSION) fatal = true;
            return false;
        }
        Bytes cipResp;
        if (!parseSendRRData(data.data(), data.size(), cipResp)) {
            why = "в ответе нет данных CIP";
            ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (!decResponse(cipResp.data(), cipResp.size(), resp)) {
            why = "ответ CIP не разобран";
            ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        ctx_.stats.lastRoundTripUs.store(uint32_t(nowMicros() - t0), std::memory_order_relaxed);
        return true;
    }
}

bool EipSession::readOne(SlaveDevice& d, const Bytes& cip, Response& resp, const char* what,
                         bool& fatal) {
    std::string why;
    if (!transact(d, cip, resp, why, fatal)) {
        note(std::string(what) + ": " + why, fatal ? TF_LINK_ERROR : TF_TIMEOUT);
        return false;
    }
    if (resp.status != ST_OK) {
        note(std::string(what) + ": " + statusText(resp.status), TF_EXCEPTION);
        ctx_.stats.exceptions.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

bool EipSession::readIdentity(SlaveDevice& d) {
    Response resp;
    bool fatal = false;
    // Get_Attributes_All отдаёт весь паспорт одним ответом; порядок полей —
    // по возрастанию номера атрибута.
    if (!readOne(d, request(SVC_GET_ATTR_ALL, pathTo(CLASS_IDENTITY, 1)), resp,
                 "чтение паспорта прибора", fatal)) {
        if (fatal) return false;
        // Прибор может не знать Get_Attributes_All — читаем по одному.
        EipIdentity id;
        bool any = false;
        for (uint16_t a = 1; a <= 7; ++a) {
            Response r1;
            if (!readOne(d, request(SVC_GET_ATTR, pathTo(CLASS_IDENTITY, 1, a)), r1,
                         "чтение атрибута Identity", fatal)) {
                if (fatal) return false;
                continue;
            }
            const uint8_t* p = r1.data.data();
            const size_t n = r1.data.size();
            double v = 0;
            switch (a) {
                case 1: if (decodeValue(T_UINT, p, n, v)) { id.vendor = uint16_t(v); any = true; } break;
                case 2: if (decodeValue(T_UINT, p, n, v)) id.deviceType = uint16_t(v); break;
                case 3: if (decodeValue(T_UINT, p, n, v)) id.productCode = uint16_t(v); break;
                case 4: if (n >= 2) { id.major = p[0]; id.minor = p[1]; } break;
                case 5: if (decodeValue(T_UINT, p, n, v)) id.status = uint16_t(v); break;
                case 6: if (decodeValue(T_UDINT, p, n, v)) id.serial = uint32_t(v); break;
                case 7: if (n >= 1 && n >= 1u + p[0])
                            id.product.assign(reinterpret_cast<const char*>(p + 1), p[0]);
                        break;
                default: break;
            }
        }
        if (!any) return false;
        std::lock_guard g(d.mtx);
        d.eipnet.id = id;
        d.eipnet.identityRead = true;
        return true;
    }

    const uint8_t* p = resp.data.data();
    const size_t n = resp.data.size();
    if (n < 15) {
        note("Паспорт прибора короче, чем положено: " + u(unsigned(n)) + " окт.", TF_LEN_ERROR);
        return false;
    }
    EipIdentity id;
    id.vendor      = uint16_t(unsigned(p[0]) | (unsigned(p[1]) << 8));
    id.deviceType  = uint16_t(unsigned(p[2]) | (unsigned(p[3]) << 8));
    id.productCode = uint16_t(unsigned(p[4]) | (unsigned(p[5]) << 8));
    id.major = p[6];
    id.minor = p[7];
    id.status = uint16_t(unsigned(p[8]) | (unsigned(p[9]) << 8));
    id.serial = uint32_t(p[10]) | (uint32_t(p[11]) << 8) | (uint32_t(p[12]) << 16) |
                (uint32_t(p[13]) << 24);
    const size_t len = p[14];
    if (15 + len <= n) id.product.assign(reinterpret_cast<const char*>(p + 15), len);
    {
        std::lock_guard g(d.mtx);
        id.state = d.eipnet.id.state;
        d.eipnet.id = id;
        d.eipnet.identityRead = true;
    }
    note("Прибор: " + eipIdentityText(id));
    return true;
}


bool EipSession::readTagList(SlaveDevice& d) {
    uint32_t start = 0;
    size_t added = 0, skipped = 0;
    // 64 обхода — заведомо больше, чем бывает у контроллера: каждый ответ
    // приносит десятки записей, а признак продолжения — статус 0x06.
    for (int round = 0; round < 64 && !stop() && ch_->alive(); ++round) {
        Response resp;
        std::string why;
        bool fatal = false;
        if (!transact(d, getInstanceAttrs(start, {1, 2}), resp, why, fatal)) {
            note("Список тегов: " + why, fatal ? TF_LINK_ERROR : TF_TIMEOUT);
            return false;
        }
        if (resp.status != ST_OK && resp.status != ST_PARTIAL_TRANSFER) {
            note("Список тегов прочитать не удалось: " + statusText(resp.status) +
                 " — у этого прибора теги задаются вручную", TF_EXCEPTION);
            return false;
        }
        std::vector<SymbolEntry> entries;
        if (!parseSymbolList(resp.data.data(), resp.data.size(), entries)) {
            note("Ответ со списком тегов не разобран", TF_LEN_ERROR);
            return false;
        }
        for (const SymbolEntry& e : entries) {
            if (e.instance + 1 > start) start = e.instance + 1;
            // Служебные теги прячем: признак — бит 12 слова типа, а также имена
            // с двоеточием (области программ, модули) и с двумя подчёркиваниями.
            if (symbolIsSystem(e.symbolType)) { ++skipped; continue; }
            if (e.name.empty() || e.name.find(':') != std::string::npos ||
                e.name.compare(0, 2, "__") == 0) { ++skipped; continue; }
            if (symbolIsStruct(e.symbolType) || symbolDims(e.symbolType) > 0) {
                ++skipped;
                continue;   // структуры и массивы читать пока нечем
            }
            const uint16_t type = symbolAtomic(e.symbolType);
            if (typeSize(type) <= 0) { ++skipped; continue; }
            std::lock_guard g(d.mtx);
            if (d.eipPoints.findTag(e.name, -1) >= 0) continue;
            EipPoint p;
            p.kind = EIP_TAG;
            p.name = e.name;
            p.type = type;
            if (!eipPointCheck(d.eipPoints, d.eipAssemblies, p, -1).empty()) { ++skipped; continue; }
            d.eipPoints.add(p);
            ++added;
        }
        if (resp.status != ST_PARTIAL_TRANSFER || entries.empty()) break;
    }
    note("Список тегов прочитан: добавлено " + u(unsigned(added)) + ", пропущено " +
         u(unsigned(skipped)) + " (служебные, структуры и массивы)");
    {
        std::lock_guard g(d.mtx);
        d.eipnet.readTags = false;
    }
    return true;
}

namespace {

// Что опрашиваем одним запросом.
struct PollItem {
    int         kind = 0;        // EipKind
    uint16_t    cls  = 0;
    uint32_t    inst = 0;
    uint16_t    attr = 0;
    std::string tag;
    Bytes       cip;
};

}  // namespace

void EipSession::pollDevice(SlaveDevice& d) {
    std::vector<PollItem> items;
    {
        std::lock_guard g(d.mtx);
        if (d.eipPoints.empty()) return;
        for (size_t i = 0; i < d.eipPoints.size(); ++i) {
            const EipPoint& p = d.eipPoints.at(i);
            if (p.kind == EIP_ATTR) {
                bool have = false;
                for (const PollItem& it : items)
                    if (it.kind == EIP_ATTR && it.cls == p.cls && it.inst == p.instance &&
                        it.attr == p.attr) { have = true; break; }
                if (have) continue;
                PollItem it;
                it.kind = EIP_ATTR;
                it.cls = p.cls;
                it.inst = p.instance;
                it.attr = p.attr;
                it.cip = request(SVC_GET_ATTR, pathTo(p.cls, p.instance, p.attr));
                items.push_back(it);
            } else if (p.kind == EIP_TAG) {
                bool have = false;
                for (const PollItem& it : items)
                    if (it.kind == EIP_TAG && it.tag == p.name) { have = true; break; }
                if (have) continue;
                Bytes path;
                std::string why;
                if (!pathTag(p.name, path, why)) continue;
                PollItem it;
                it.kind = EIP_TAG;
                it.tag = p.name;
                it.cip = readTag(path, 1);
                items.push_back(it);
            }
        }
        for (const EipAssembly& a : d.eipAssemblies) {
            bool used = false;
            for (size_t i = 0; i < d.eipPoints.size() && !used; ++i)
                used = d.eipPoints.at(i).kind == EIP_ASSEMBLY &&
                       d.eipPoints.at(i).asmInstance == a.instance;
            if (!used) continue;
            PollItem it;
            it.kind = EIP_ASSEMBLY;
            it.inst = a.instance;
            it.cip = request(SVC_GET_ATTR, pathTo(CLASS_ASSEMBLY, a.instance, ASM_DATA));
            items.push_back(it);
        }
    }
    if (items.empty()) return;

    DevState& st = state(d);
    const uint64_t now = nowMicros();

    // Сохранить ответ одного элемента опроса.
    auto store = [&](const PollItem& it, const Response& r) {
        std::lock_guard g(d.mtx);
        if (it.kind == EIP_ATTR) {
            eipDecodeAttr(d, d.eipPoints, it.cls, it.inst, it.attr, r.data.data(), r.data.size(),
                          now, false);
        } else if (it.kind == EIP_TAG) {
            CipValue v;
            if (parseTagValue(r.data.data(), r.data.size(), v))
                eipDecodeTag(d, d.eipPoints, it.tag, v.data.data(), v.data.size(), now, false);
        } else {
            const int ai = eipFindAssembly(d.eipAssemblies, uint16_t(it.inst));
            if (ai >= 0)
                eipAssemblyStore(d, d.eipPoints, d.eipAssemblies[size_t(ai)], r.data.data(),
                                 r.data.size(), now);
        }
    };
    auto failItem = [&](const PollItem& it, const std::string& why) {
        std::lock_guard g(d.mtx);
        for (size_t i = 0; i < d.eipPoints.size(); ++i) {
            EipPoint& p = d.eipPoints.at(i);
            const bool mine = (it.kind == EIP_ATTR && p.kind == EIP_ATTR && p.cls == it.cls &&
                               p.instance == it.inst && p.attr == it.attr) ||
                              (it.kind == EIP_TAG && p.kind == EIP_TAG && p.name == it.tag) ||
                              (it.kind == EIP_ASSEMBLY && p.kind == EIP_ASSEMBLY &&
                               p.asmInstance == it.inst);
            if (!mine) continue;
            p.fresh = false;
            p.lastError = why;
        }
    };

    size_t i = 0;
    while (i < items.size() && !stop() && ch_->alive()) {
        const size_t left = items.size() - i;
        size_t group = 1;
        if (ctx_.cfg.eip.packRequests && st.packing && left > 1)
            group = std::min<size_t>(left, ctx_.cfg.eip.maxPacked ? ctx_.cfg.eip.maxPacked : 1);
        if (group > 1) {
            std::vector<Bytes> parts;
            for (size_t k = 0; k < group; ++k) parts.push_back(items[i + k].cip);
            Response resp;
            std::string why;
            bool fatal = false;
            const Bytes cip = request(SVC_MULTIPLE, pathTo(CLASS_MSG_ROUTER, 1),
                                      multipleData(parts));
            if (!transact(d, cip, resp, why, fatal)) {
                for (size_t k = 0; k < group; ++k) failItem(items[i + k], why);
                note("Опрос пачкой: " + why, fatal ? TF_LINK_ERROR : TF_TIMEOUT);
                if (fatal) return;
                i += group;
                continue;
            }
            if (resp.status != ST_OK) {
                // Прибор не умеет объединять запросы — переходим на одиночные
                // и повторяем ту же пачку.
                st.packing = false;
                note("Прибор не принял Multiple_Service_Packet (" + statusText(resp.status) +
                     ") — дальше опрашиваем по одному");
                continue;
            }
            std::vector<Bytes> answers;
            if (!parseMultiple(resp.data.data(), resp.data.size(), answers) ||
                answers.size() != group) {
                st.packing = false;
                note("Ответ на Multiple_Service_Packet не разобран — дальше по одному",
                     TF_LEN_ERROR);
                continue;
            }
            for (size_t k = 0; k < group; ++k) {
                Response one;
                if (!decResponse(answers[k].data(), answers[k].size(), one)) {
                    failItem(items[i + k], "ответ не разобран");
                    continue;
                }
                if (one.status != ST_OK) {
                    failItem(items[i + k], statusText(one.status));
                    continue;
                }
                store(items[i + k], one);
            }
            i += group;
            continue;
        }

        Response resp;
        std::string why;
        bool fatal = false;
        if (!transact(d, items[i].cip, resp, why, fatal)) {
            failItem(items[i], why);
            note("Опрос: " + why, fatal ? TF_LINK_ERROR : TF_TIMEOUT);
            if (fatal) return;
        } else if (resp.status != ST_OK) {
            failItem(items[i], statusText(resp.status));
        } else {
            store(items[i], resp);
        }
        ++i;
        if (ctx_.cfg.interFrameDelayMs) ctx_.host.sleepMs(ctx_.cfg.interFrameDelayMs);
    }
}

bool EipSession::readPoint(SlaveDevice& d, EipPoint& p, std::string& why) {
    Bytes cip;
    {
        std::lock_guard g(d.mtx);
        if (p.kind == EIP_ATTR) {
            cip = request(SVC_GET_ATTR, pathTo(p.cls, p.instance, p.attr));
        } else if (p.kind == EIP_ASSEMBLY) {
            cip = request(SVC_GET_ATTR, pathTo(CLASS_ASSEMBLY, p.asmInstance, ASM_DATA));
        } else {
            Bytes path;
            if (!pathTag(p.name, path, why)) return false;
            cip = readTag(path, 1);
        }
    }
    Response resp;
    bool fatal = false;
    if (!transact(d, cip, resp, why, fatal)) return false;
    if (resp.status != ST_OK) {
        why = statusText(resp.status);
        return false;
    }
    std::lock_guard g(d.mtx);
    const uint64_t now = nowMicros();
    if (p.kind == EIP_ATTR)
        return eipDecodeAttr(d, d.eipPoints, p.cls, p.instance, p.attr, resp.data.data(),
                             resp.data.size(), now, false);
    if (p.kind == EIP_ASSEMBLY) {
        const int ai = eipFindAssembly(d.eipAssemblies, p.asmInstance);
        if (ai < 0) { why = "сборки нет в списке"; return false; }
        return eipAssemblyStore(d, d.eipPoints, d.eipAssemblies[size_t(ai)], resp.data.data(),
                                resp.data.size(), now);
    }
    CipValue v;
    if (!parseTagValue(resp.data.data(), resp.data.size(), v)) {
        why = "в ответе нет типа значения";
        return false;
    }
    return eipDecodeTag(d, d.eipPoints, p.name, v.data.data(), v.data.size(), now, false);
}

bool EipSession::writePoint(SlaveDevice& d, EipPoint& p, double v, std::string& why) {
    // Что писать и куда — собираем под замком, обмен ведём без него.
    int      kind = p.kind;
    int      bit  = p.bit;
    uint16_t type = p.type;
    uint16_t cls  = p.cls;
    uint32_t inst = p.instance;
    uint16_t attr = p.attr;
    uint16_t asmI = p.asmInstance;
    uint16_t asmO = p.asmOffset;
    std::string tag = p.name;
    size_t   sz = 0;
    uint16_t asmSize = 0;
    {
        std::lock_guard g(d.mtx);
        sz = eipPointSize(p);
        if (kind == EIP_ASSEMBLY) {
            const int ai = eipFindAssembly(d.eipAssemblies, asmI);
            if (ai < 0) { why = "сборки нет в списке"; return false; }
            if (!d.eipAssemblies[size_t(ai)].writable) { why = "сборка только для чтения"; return false; }
            asmSize = d.eipAssemblies[size_t(ai)].size;
        }
    }
    if (!sz) { why = "тип точки не годится"; return false; }

    Response resp;
    bool fatal = false;

    if (kind == EIP_TAG) {
        Bytes path;
        if (!pathTag(tag, path, why)) return false;
        Bytes cip;
        if (bit >= 0) {
            Bytes orM, andM;
            bitMasks(sz, unsigned(bit), v != 0.0, orM, andM);
            cip = readModifyWrite(path, orM, andM);
        } else {
            Bytes val;
            if (!encodeValue(type, v, val)) { why = "значение не кодируется"; return false; }
            cip = writeTag(path, type, 1, val);
        }
        if (!transact(d, cip, resp, why, fatal)) return false;
        if (resp.status != ST_OK) { why = statusText(resp.status); return false; }
    } else {
        // Атрибут и сборка пишутся целиком, поэтому сначала читаем, потом
        // правим нужные октеты и пишем обратно.
        const Bytes rdPath = (kind == EIP_ASSEMBLY) ? pathTo(CLASS_ASSEMBLY, asmI, ASM_DATA)
                                                    : pathTo(cls, inst, attr);
        if (!transact(d, request(SVC_GET_ATTR, rdPath), resp, why, fatal)) return false;
        if (resp.status != ST_OK) { why = statusText(resp.status); return false; }
        Bytes buf = resp.data;
        const size_t need = (kind == EIP_ASSEMBLY) ? size_t(asmO) + sz : sz;
        if (buf.size() < need) {
            why = "прибор отдал " + u(unsigned(buf.size())) + " окт. — для записи мало";
            return false;
        }
        if (kind == EIP_ASSEMBLY && asmSize && buf.size() > asmSize) buf.resize(asmSize);
        const size_t off = (kind == EIP_ASSEMBLY) ? size_t(asmO) : 0;
        if (bit >= 0) {
            const size_t byte = off + size_t(bit) / 8;
            const uint8_t m = uint8_t(1u << (size_t(bit) % 8));
            if (v != 0.0) buf[byte] = uint8_t(buf[byte] | m);
            else          buf[byte] = uint8_t(buf[byte] & ~m);
        } else {
            Bytes val;
            if (!encodeValue(type, v, val) || val.size() != sz) {
                why = "значение не кодируется";
                return false;
            }
            std::memcpy(buf.data() + off, val.data(), sz);
        }
        Bytes cip;
        encRequest(cip, SVC_SET_ATTR, rdPath, buf);
        if (!transact(d, cip, resp, why, fatal)) return false;
        if (resp.status != ST_OK) { why = statusText(resp.status); return false; }
    }

    std::lock_guard g(d.mtx);
    eipStoreValue(d, p, v, nowMicros());
    return true;
}

void EipSession::markStale(SlaveDevice& d, const std::string& why) {
    std::lock_guard g(d.mtx);
    for (size_t i = 0; i < d.eipPoints.size(); ++i) {
        d.eipPoints.at(i).fresh = false;
        d.eipPoints.at(i).lastError = why;
    }
}

bool EipSession::haveCommands() {
    std::lock_guard g(ctx_.shared.cmds.mtx);
    return !ctx_.shared.cmds.pending.empty();
}

void EipSession::serviceCommands() {
    ProtoCommand c;
    while (ctx_.shared.cmds.take(c) && !stop() && ch_->alive()) runCommand(c);
}

void EipSession::runCommand(const ProtoCommand& c) {
    ProtoCommandQueue& q = ctx_.shared.cmds;
    SlaveDevice* d = nullptr;
    for (SlaveDevice* x : linkDevices())
        if (x->id == c.deviceId) d = x;
    if (!d) { q.report(c.id, PCS_FAILED, "прибора нет на этом канале"); return; }

    if (c.kind == PCMD_EIP_READ_TAGS) {
        if (readTagList(*d)) {
            state(*d).tagsDone = true;
            q.report(c.id, PCS_OK, "список тегов прочитан");
        } else {
            q.report(c.id, PCS_FAILED, "список тегов прочитать не удалось");
        }
        return;
    }

    if (c.kind == PCMD_EIP_IDENTITY) {
        if (readIdentity(*d)) {
            state(*d).identityDone = true;
            q.report(c.id, PCS_OK, "паспорт прочитан");
        } else {
            q.report(c.id, PCS_FAILED, "паспорт прочитать не удалось");
        }
        return;
    }

    size_t idx = c.record;
    bool have = false;
    {
        std::lock_guard g(d->mtx);
        have = idx < d->eipPoints.size();
    }
    if (!have) { q.report(c.id, PCS_FAILED, "такой точки у прибора нет"); return; }

    std::string why;
    if (c.kind == PCMD_EIP_READ) {
        EipPoint& p = d->eipPoints.at(idx);
        if (readPoint(*d, p, why)) {
            std::lock_guard g(d->mtx);
            q.report(c.id, PCS_OK, "прочитано: " + eipValueText(p, eipRead(*d, p)));
        } else {
            q.report(c.id, PCS_FAILED, why.empty() ? "чтение не удалось" : why);
        }
        return;
    }
    if (c.kind == PCMD_EIP_WRITE) {
        EipPoint& p = d->eipPoints.at(idx);
        bool writable = false;
        { std::lock_guard g(d->mtx); writable = p.writable; }
        if (!writable) { q.report(c.id, PCS_FAILED, "точка объявлена только для чтения"); return; }
        if (writePoint(*d, p, c.value, why)) q.report(c.id, PCS_OK, "записано");
        else q.report(c.id, PCS_FAILED, why.empty() ? "запись не удалась" : why);
        return;
    }
    q.report(c.id, PCS_FAILED, "эта команда не для EtherNet/IP");
}

void EipSession::runScan() {
    EipScanState& s = ctx_.shared.eipScan;
    std::string target;
    {
        std::lock_guard g(s.mtx);
        s.request = false;
        s.running = true;
        s.done = false;
        s.cancel = false;
        s.found.clear();
        target = s.target.empty() ? ctx_.cfg.eip.broadcast : s.target;
        s.progress = "ListIdentity отправлен, ждём ответы…";
    }
    auto finish = [&](const std::string& text) {
        std::lock_guard g(s.mtx);
        s.running = false;
        s.done = true;
        s.progress = text;
    };

    uint32_t ip = 0xFFFFFFFFu;
    if (!parseIpv4(target, ip)) {
        finish("Адрес «" + target + "» не похож на IPv4 — поиск не начат");
        return;
    }
    UdpSocket sock;
    std::string err;
    if (!sock.bindOn("0.0.0.0", 0, err)) {
        finish("Не удалось открыть UDP-сокет: " + err);
        return;
    }
    UdpPeer to;
    to.ip = ip;
    to.port = ctx_.cfg.net.port ? ctx_.cfg.net.port : TCP_PORT;
    uint8_t ctx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const Bytes req = packet(CMD_LIST_IDENTITY, 0, Bytes{}, ctx);
    if (sock.sendTo(req.data(), int(req.size()), to) < 0) {
        finish("ListIdentity отправить не удалось");
        return;
    }
    logPacket(DIR_TX, req.data(), req.size(), TF_BROADCAST);

    uint8_t buf[600];
    for (uint32_t t = 0; t < kScanWaitMs && !stop(); t += 200) {
        UdpPeer from;
        for (;;) {
            const int n = sock.recvFrom(buf, int(sizeof(buf)), 0, from);
            if (n <= 0) break;
            Header h;
            if (!parseHeader(buf, size_t(n), h) || h.command != CMD_LIST_IDENTITY) continue;
            Identity id;
            if (!parseListIdentity(buf + HEADER_SIZE,
                                   size_t(n) > HEADER_SIZE ? size_t(n) - HEADER_SIZE : 0, id))
                continue;
            logPacket(DIR_RX, buf, size_t(n), TF_BROADCAST);
            EipFound f;
            f.ip = id.ip ? id.ip : from.ip;
            f.port = id.port ? id.port : from.port;
            f.vendor = id.vendor;
            f.deviceType = id.deviceType;
            f.productCode = id.productCode;
            f.major = id.major;
            f.minor = id.minor;
            f.status = id.status;
            f.serial = id.serial;
            f.product = id.product;
            f.state = id.state;
            std::lock_guard g(s.mtx);
            bool dup = false;
            for (const EipFound& x : s.found)
                if (x.ip == f.ip && x.port == f.port && x.serial == f.serial) dup = true;
            if (!dup) s.found.push_back(f);
        }
        ctx_.host.sleepMs(200);
        std::lock_guard g(s.mtx);
        if (s.cancel) break;
        s.progress = "Ждём ответы… найдено: " + u(unsigned(s.found.size()));
    }
    size_t count = 0;
    bool cancelled = false;
    {
        std::lock_guard g(s.mtx);
        count = s.found.size();
        cancelled = s.cancel;
    }
    finish((cancelled ? "Поиск прерван. Найдено: " : "Поиск закончен. Найдено: ") +
           u(unsigned(count)));
}

void EipSession::clientLoop() {
    if (!openSession()) {
        for (SlaveDevice* d : linkDevices()) markStale(*d, "сессия не открыта");
        return;
    }
    uint64_t nextPollUs = 0;
    while (!stop() && ch_->alive()) {
        bool wantScan = false;
        {
            std::lock_guard g(ctx_.shared.eipScan.mtx);
            wantScan = ctx_.shared.eipScan.request;
        }
        if (wantScan) runScan();
        if (haveCommands()) serviceCommands();
        if (stop() || !ch_->alive()) break;

        const uint64_t now = nowMicros();
        if (now >= nextPollUs) {
            nextPollUs = now + uint64_t(ctx_.cfg.eip.pollMs ? ctx_.cfg.eip.pollMs : 1000) * 1000ull;
            for (SlaveDevice* d : linkDevices()) {
                if (stop() || !ch_->alive()) break;
                DevState& st = state(*d);
                if (!st.identityDone && nowMicros() >= st.nextIdentityUs) {
                    if (readIdentity(*d)) st.identityDone = true;
                    else st.nextIdentityUs = nowMicros() + 10000000ull;   // 10 с
                }
                bool wantTags = false;
                { std::lock_guard g(d->mtx); wantTags = d->eipnet.readTags; }
                if (wantTags && !st.tagsDone) {
                    st.tagsDone = true;       // одна попытка на сессию
                    readTagList(*d);
                }
                pollDevice(*d);
            }
        }
        ctx_.host.sleepMs(10);
    }
    closeSession();
}

// =================================================================== запуск ==
void EipSession::run(IChannel& ch) {
    ch_ = &ch;
    rx_.clear();
    srvSession_ = 0;
    session_ = 0;
    if (ctx_.cfg.kind != LINK_TCP_SERVER && ctx_.cfg.kind != LINK_TCP_CLIENT) {
        note("EtherNet/IP работает поверх TCP — выберите в канале «TCP-сервер» "
             "(адаптер) или «TCP-клиент» (сканер)", TF_LINK_ERROR);
        ctx_.host.sleepMs(1000);
        return;
    }
    if (ctx_.cfg.role == ROLE_MASTER) {
        clientLoop();
        ctx_.shared.cmds.failAll("связь прервалась — команда не доставлена");
        for (SlaveDevice* d : linkDevices()) markStale(*d, "связь прервалась");
        std::lock_guard g(ctx_.shared.eipScan.mtx);
        ctx_.shared.eipScan.running = false;
    } else {
        serverLoop();
    }
}

}  // namespace mb
