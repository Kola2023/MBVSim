#include "collect.h"

#include "../../core/datamodel.h"
#include "../../core/traffic.h"

namespace mb {
namespace iec {

namespace {

// Разложить собранные объекты по ASDU: по типам, по столько, сколько влезает.
void pack(const std::vector<uint8_t>& types,
          const std::vector<std::vector<Object>>& byType, const Params& pr,
          uint16_t ca, uint8_t originator, uint8_t cot, std::vector<Asdu>& out) {
    for (size_t i = 0; i < types.size(); ++i) {
        const int per = objectsPerAsdu(types[i], pr, false);
        if (per <= 0) continue;
        for (size_t off = 0; off < byType[i].size(); off += size_t(per)) {
            Asdu a;
            a.type          = types[i];
            a.cause         = cot;
            a.originator    = originator;
            a.commonAddress = ca;
            const size_t end = (off + size_t(per) < byType[i].size())
                                   ? off + size_t(per) : byType[i].size();
            a.objects.assign(byType[i].begin() + ptrdiff_t(off),
                             byType[i].begin() + ptrdiff_t(end));
            out.push_back(std::move(a));
        }
    }
}

void addObject(std::vector<uint8_t>& types, std::vector<std::vector<Object>>& byType,
               uint8_t type, const Object& o) {
    size_t idx = types.size();
    for (size_t i = 0; i < types.size(); ++i)
        if (types[i] == type) { idx = i; break; }
    if (idx == types.size()) { types.push_back(type); byType.emplace_back(); }
    byType[idx].push_back(o);
}

// Тип без метки времени — тот, которым отдают картину по опросу.
uint8_t untimed(uint8_t t) {
    switch (t) {
        case M_SP_TB_1: return M_SP_NA_1;
        case M_DP_TB_1: return M_DP_NA_1;
        case M_ST_TB_1: return M_ST_NA_1;
        case M_ME_TD_1: return M_ME_NA_1;
        case M_ME_TE_1: return M_ME_NB_1;
        case M_ME_TF_1: return M_ME_NC_1;
        default:        return t;
    }
}

}  // namespace

void collectAll(SlaveDevice& d, const Params& pr, uint16_t commonAddress,
                uint8_t originator, uint8_t cot, int group, std::vector<Asdu>& out) {
    std::vector<uint8_t> types;
    std::vector<std::vector<Object>> byType;
    {
        std::lock_guard g(d.mtx);
        for (IecPoint& p : d.iecPoints.all()) {
            if (group && p.group != uint8_t(group)) continue;
            // Команды по общему опросу не отдаются: у них нет состояния.
            if (typeIsCommand(p.type)) continue;

            Object o;
            o.ioa = p.ioa;
            uint64_t ts = 0;
            o.value = iecReadValue(d, p, o.quality, ts);
            addObject(types, byType, untimed(p.type), o);

            p.lastSent    = o.value;
            p.lastQuality = o.quality;
        }
    }
    pack(types, byType, pr, commonAddress, originator, cot, out);
}

void collectChanged(SlaveDevice& d, const Params& pr, uint16_t commonAddress,
                    uint8_t originator, std::vector<Asdu>& out) {
    std::vector<uint8_t> types;
    std::vector<std::vector<Object>> byType;
    {
        std::lock_guard g(d.mtx);
        for (IecPoint& p : d.iecPoints.all()) {
            if (!p.spontaneous || typeIsCommand(p.type)) continue;

            Object o;
            o.ioa = p.ioa;
            uint64_t ts = 0;
            o.value = iecReadValue(d, p, o.quality, ts);

            // Первая передача — тоже изменение: иначе точка, не менявшаяся с
            // запуска, не уйдёт никогда, и в СКАДА её не будет вовсе.
            const bool first   = (p.lastQuality == 0xFF);
            const bool changed = first ||
                                 o.value.kind != p.lastSent.kind ||
                                 o.value.i != p.lastSent.i ||
                                 o.value.f != p.lastSent.f ||
                                 o.quality != p.lastQuality;
            if (!changed) continue;

            if (typeHasTime(p.type))
                o.time = Time56::fromUnixMicros(ts ? ts : nowWallMicros());
            addObject(types, byType, p.type, o);

            p.lastSent    = o.value;
            p.lastQuality = o.quality;
        }
    }
    pack(types, byType, pr, commonAddress, originator, COT_SPONTANEOUS, out);
}

}  // namespace iec
}  // namespace mb
