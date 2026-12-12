#include "project.h"

#include <cstdio>

namespace mb {

const char* linkKindName(LinkKind k) {
    switch (k) {
        case LINK_SERIAL:     return "COM-порт";
        case LINK_TCP_SERVER: return "TCP-сервер";
        case LINK_TCP_CLIENT: return "TCP-клиент";
        case LINK_UDP:        return "UDP";
        case LINK_MBPLUS:     return "Modbus Plus";
        default:              return "?";
    }
}

const char* protoKindName(ProtoKind p) {
    switch (p) {
        case PROTO_MODBUS: return "Modbus";
        case PROTO_IEC104: return "МЭК 60870-5-104";
        case PROTO_IEC101: return "МЭК 60870-5-101";
        case PROTO_MBUS:   return "M-Bus";
        case PROTO_BACNET: return "BACnet/IP";
        case PROTO_EIP:    return "EtherNet/IP";
        default:           return "?";
    }
}

std::string LinkConfig::describe() const {
    char b[256];
    // Обрамление имеет смысл только у Modbus; у остальных протоколов оно
    // задано ими самими, и в подписи канала честнее назвать протокол.
    const char* fr = (protocol == PROTO_MODBUS) ? modeName(mode) : protoKindName(protocol);
    if (kind == LINK_SERIAL) {
        std::snprintf(b, sizeof(b), "%s  %u %u%c%s  %s",
                      serial.port.c_str(), unsigned(serial.baud), unsigned(serial.dataBits),
                      parityName(serial.parity)[0], stopBitsName(serial.stopBits), fr);
    } else if (kind == LINK_MBPLUS) {
        // У Modbus Plus нет ни порта, ни адреса: есть адаптер и имя пути. У
        // мастера в нём маршрут до чужого узла, у слейва — номер своего пути,
        // поэтому и подписи разные.
        char who[32];
        if (mbPlusIsVirtual(mbplus)) std::snprintf(who, sizeof(who), "виртуальная сеть");
        else                          std::snprintf(who, sizeof(who), "адаптер %d", mbplus.adapter);

        if (role == ROLE_MASTER) {
            std::snprintf(b, sizeof(b), "%s, маршрут %s, путь %s",
                          who, mbPlusRouteText(mbplus.route).c_str(),
                          mbplus.programPath ? "программы" : "данных");
        } else if (mbPlusIsVirtual(mbplus)) {
            std::snprintf(b, sizeof(b), "%s, узел %u, свой путь %s №%u",
                          who, unsigned(mbplus.virtualNode),
                          mbplus.programPath ? "программы" : "данных",
                          unsigned(mbplus.slavePath));
        } else {
            std::snprintf(b, sizeof(b), "%s, свой путь %s №%u",
                          who, mbplus.programPath ? "программы" : "данных",
                          unsigned(mbplus.slavePath));
        }
    } else if (kind == LINK_UDP) {
        std::snprintf(b, sizeof(b), "UDP %s:%u  %s",
                      net.host.empty() ? "0.0.0.0" : net.host.c_str(), unsigned(net.port), fr);
    } else if (kind == LINK_TCP_SERVER) {
        std::snprintf(b, sizeof(b), "%s:%u (слушает)  %s",
                      net.host.c_str(), unsigned(net.port), fr);
    } else {
        std::snprintf(b, sizeof(b), "%s:%u  %s",
                      net.host.c_str(), unsigned(net.port), fr);
    }
    return b;
}

// ----------------------------------------------------------------- Project --
Project::Project() {
    traffic.setCapacity(20000);
}

void Project::bumpIds() {
    for (const auto& l : links) if (l.id > lastLinkId_) lastLinkId_ = l.id;
    for (const auto& d : devices) if (d->id > lastDeviceId_) lastDeviceId_ = d->id;
    for (const auto& p : polls) if (p.id > lastPollId_) lastPollId_ = p.id;
    for (const auto& w : writes) if (w.id > lastWriteId_) lastWriteId_ = w.id;
}

LinkConfig* Project::findLink(int id) {
    for (auto& l : links) if (l.id == id) return &l;
    return nullptr;
}

SlaveDevice* Project::findDevice(int id) {
    for (auto& d : devices) if (d->id == id) return d.get();
    return nullptr;
}

int Project::pollIndexById(int id) const {
    for (size_t i = 0; i < polls.size(); ++i) if (polls[i].id == id) return int(i);
    return -1;
}

int Project::writeIndexById(int id) const {
    for (size_t i = 0; i < writes.size(); ++i) if (writes[i].id == id) return int(i);
    return -1;
}

std::vector<SlaveDevice*> Project::devicesForLink(int linkId) {
    std::vector<SlaveDevice*> v;
    for (auto& d : devices)
        if (d->enabled && (d->linkId == linkId || d->linkId < 0)) v.push_back(d.get());
    return v;
}

SlaveDevice* Project::deviceFor(int linkId, uint8_t unitId) {
    for (auto& d : devices) {
        if (!d->enabled) continue;
        if (d->linkId >= 0 && d->linkId != linkId) continue;
        if (d->unitId == unitId) return d.get();
    }
    return nullptr;
}

void Project::addDefaultLink() {
    LinkConfig l;
    l.id = nextLinkId();
    char b[64];
    std::snprintf(b, sizeof(b), "Канал %d", l.id);
    l.name = b;
    links.push_back(l);
    dirty = true;
}

void Project::addDefaultDevice(int linkId) {
    auto d = std::make_unique<SlaveDevice>();
    d->id = nextDeviceId();
    d->linkId = linkId;
    // Подбираем свободный Unit ID на этом канале.
    uint8_t u = 1;
    for (; u < 248; ++u) {
        bool busy = false;
        for (auto& e : devices)
            if (e->unitId == u && (e->linkId == linkId || e->linkId < 0 || linkId < 0)) { busy = true; break; }
        if (!busy) break;
    }
    d->unitId = u;
    char b[64];
    std::snprintf(b, sizeof(b), "Устройство %u", unsigned(u));
    d->name = b;
    // Листов у нового устройства нет: какие таблицы у прибора есть и что в них
    // лежит, знает только тот, кто его заводит. Пустое устройство честнее, чем
    // десять holding-регистров, которых у настоящего прибора может не быть
    // вовсе, — и их потом приходилось бы удалять.
    devices.push_back(std::move(d));
    dirty = true;
}

void Project::addDefaultPoll(int linkId) {
    PollDef p;
    p.id = nextPollId();
    p.linkId = linkId;
    char b[64];
    std::snprintf(b, sizeof(b), "Опрос %d", p.id);
    p.name = b;
    polls.push_back(p);
    pollStates.push_back(std::make_shared<PollState>());
    dirty = true;
}

void Project::addDefaultWrite(int linkId) {
    WriteDef w;
    w.id = nextWriteId();
    w.linkId = linkId;
    char b[64];
    std::snprintf(b, sizeof(b), "Запись %d", w.id);
    w.name = b;
    w.normalize();
    writes.push_back(w);
    writeStates.push_back(std::make_shared<WriteState>());
    dirty = true;
}

void Project::removeWrite(int id) {
    const int idx = writeIndexById(id);
    if (idx < 0) return;
    writes.erase(writes.begin() + idx);
    writeStates.erase(writeStates.begin() + idx);
    dirty = true;
}

void Project::removeLink(int id) {
    for (size_t i = 0; i < links.size(); ++i)
        if (links[i].id == id) { links.erase(links.begin() + ptrdiff_t(i)); break; }
    for (auto& d : devices) if (d->linkId == id) d->linkId = -1;
    for (size_t i = polls.size(); i-- > 0;)
        if (polls[i].linkId == id) removePoll(polls[i].id);
    for (size_t i = writes.size(); i-- > 0;)
        if (writes[i].linkId == id) removeWrite(writes[i].id);
    dirty = true;
}

void Project::removeDevice(int id) {
    for (size_t i = 0; i < devices.size(); ++i)
        if (devices[i]->id == id) { devices.erase(devices.begin() + ptrdiff_t(i)); break; }
    dirty = true;
}

void Project::removePoll(int id) {
    const int idx = pollIndexById(id);
    if (idx < 0) return;
    polls.erase(polls.begin() + idx);
    pollStates.erase(pollStates.begin() + idx);
    dirty = true;
}

void Project::clear() {
    links.clear();
    devices.clear();
    polls.clear();
    pollStates.clear();
    writes.clear();
    writeStates.clear();
    traffic.clear();
    {
        std::lock_guard g(statsMtx_);
        stats_.clear();
    }
    lastLinkId_ = lastDeviceId_ = lastPollId_ = lastWriteId_ = 0;
    fileName.clear();
    title = "Новый проект";
    dirty = false;
}

LinkStats& Project::statsFor(int linkId) {
    std::lock_guard g(statsMtx_);
    for (auto& s : stats_) if (s.first == linkId) return *s.second;
    stats_.emplace_back(linkId, std::make_unique<LinkStats>());
    return *stats_.back().second;
}

// ------------------------------------------------------------- PollDef -----
// Раскладка диапазона регистров на значения — общая для определения опроса и
// определения записи: и там, и там строка таблицы — это значение со своим
// видом, а не адрес.
namespace {
using ValueCells = std::map<uint16_t, PollDef::Cell>;

std::vector<PollDef::Row> layoutValues(uint16_t address, uint32_t quantity, bool words,
                                       Format format, ByteOrder order, const ValueCells& cells) {
    std::vector<PollDef::Row> out;
    if (!words) {
        out.reserve(quantity);
        for (uint32_t i = 0; i < quantity; ++i) {
            PollDef::Row r;
            r.addr = uint16_t(address + i);
            out.push_back(r);
        }
        return out;
    }
    const uint32_t end = uint32_t(address) + quantity;
    for (uint32_t a = address; a < end;) {
        PollDef::Row r;
        r.addr = uint16_t(a);
        const auto it = cells.find(uint16_t(a));
        if (it != cells.end()) {
            r.format = it->second.format;
            r.order  = it->second.order;
            r.own    = true;
        } else {
            r.format = format;
            r.order  = order;
        }
        int span = formatRegCount(r.format);
        if (a + uint32_t(span) > end) {
            // Хвост короче значения: показываем словами, как они пришли.
            span = 1;
            r.format = FMT_UNSIGNED;
        }
        r.span = uint8_t(span);
        out.push_back(r);
        a += uint32_t(span);
    }
    return out;
}

bool setValueCell(uint16_t address, uint32_t quantity, ByteOrder defOrder, ValueCells& cells,
                  const std::vector<PollDef::Row>& rows, uint16_t addr, Format f, ByteOrder o) {
    size_t at = rows.size();
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].addr == addr) { at = i; break; }
    if (at == rows.size()) return false;
    const uint32_t end = uint32_t(address) + quantity;
    const uint32_t span = uint32_t(formatRegCount(f));
    if (uint32_t(addr) + span > end) return false;

    // Диапазон, который затронет правка: прежнее значение целиком и все
    // значения, на которые наступит новое.
    uint32_t stop = uint32_t(addr) + rows[at].span;
    for (size_t i = at + 1; i < rows.size() && rows[i].addr < uint32_t(addr) + span; ++i)
        stop = uint32_t(rows[i].addr) + rows[i].span;
    if (stop < uint32_t(addr) + span) stop = uint32_t(addr) + span;

    for (uint32_t a = addr; a < stop; ++a) cells.erase(uint16_t(a));
    PollDef::Cell c;
    c.format = f;
    c.order  = o;
    cells[addr] = c;
    // Остаток затронутого диапазона — отдельные слова: так строки ниже
    // остаются на своих адресах, а не сдвигаются на регистр.
    for (uint32_t a = uint32_t(addr) + span; a < stop; ++a) {
        PollDef::Cell w;
        w.format = FMT_UNSIGNED;
        w.order  = defOrder;
        cells[uint16_t(a)] = w;
    }
    return true;
}

void pruneValueCells(uint16_t address, uint32_t quantity, ValueCells& cells) {
    const uint32_t end = uint32_t(address) + quantity;
    for (auto it = cells.begin(); it != cells.end();) {
        if (it->first < address || it->first >= end) it = cells.erase(it);
        else ++it;
    }
}
}  // namespace

std::vector<PollDef::Row> PollDef::layout() const {
    const bool words = !isBitFc() && (fc == FC_READ_HOLDING || fc == FC_READ_INPUT ||
                                      fc == FC_RW_MULTI_REGS || fc == FC_READ_FIFO_QUEUE);
    return layoutValues(address, quantity, words, format, order, cells);
}

bool PollDef::setCell(uint16_t addr, Format f, ByteOrder o) {
    if (isBitFc()) return false;
    return setValueCell(address, quantity, order, cells, layout(), addr, f, o);
}

void PollDef::pruneCells() { pruneValueCells(address, quantity, cells); }

// ------------------------------------------------------------- WriteDef ----
// Вид значений записи хранится по номеру регистра от её начала, поэтому
// раскладка считается от нуля, а адреса подставляются в готовые строки.
std::vector<PollDef::Row> WriteDef::layout() const {
    std::vector<PollDef::Row> rows =
        layoutValues(0, effectiveQuantity(), hasWords(), format, order, cells);
    for (PollDef::Row& r : rows) r.addr = uint16_t(r.addr + address);
    return rows;
}

bool WriteDef::setCell(uint16_t addr, Format f, ByteOrder o) {
    if (!hasWords() || addr < address) return false;
    const uint32_t n = effectiveQuantity();
    return setValueCell(0, n, order, cells, layoutValues(0, n, true, format, order, cells),
                        uint16_t(addr - address), f, o);
}

void WriteDef::pruneCells() { pruneValueCells(0, effectiveQuantity(), cells); }

std::vector<RegChunk> PollDef::chunks(uint16_t limit) const {
    std::vector<RegChunk> out;
    if (!quantity) return out;
    if (!limit || limit >= quantity) {
        out.push_back({address, quantity});
        return out;
    }
    uint32_t start = address, len = 0;
    for (const Row& r : layout()) {
        if (r.span > limit) return {};                 // значение длиннее предела
        if (len + r.span > limit) {
            out.push_back({uint16_t(start), uint16_t(len)});
            start += len;
            len = 0;
        }
        len += r.span;
    }
    if (len) out.push_back({uint16_t(start), uint16_t(len)});
    return out;
}

}  // namespace mb
