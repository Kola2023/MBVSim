// Проверка разборщиков на случайных данных. Сборка под Linux (из каталога tests):
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined fuzz_codecs.cpp ../src/core/{crc,types,tag,traffic,event}.cpp \\
//       ../src/proto/iec/{asdu,apci,ft12}.cpp ../src/proto/mbus/mbuscodec.cpp ../src/proto/bacnet/baccodec.cpp ../src/proto/eip/eipcodec.cpp -o fuzz_codecs -lpthread
// Замечаний санитайзеров быть не должно.
// Случайные и «почти правильные» данные в разборщики МЭК, M-Bus, BACnet и EtherNet/IP.
#include "../src/proto/iec/asdu.h"
#include "../src/proto/iec/apci.h"
#include "../src/proto/iec/ft12.h"
#include "../src/proto/mbus/mbuscodec.h"
#include "../src/proto/bacnet/baccodec.h"
#include "../src/proto/eip/eipcodec.h"
#include <cstdio>
#include <random>
using namespace mb;
static std::mt19937 rng(987);
static void fill(uint8_t* b, size_t n, int style) {
    for (size_t i = 0; i < n; ++i) b[i] = uint8_t(style == 0 ? rng() : style == 1 ? (rng() % 4 ? rng() % 8 : rng()) : (rng() % 3 ? 0 : rng()));
}
int main() {
    uint8_t b[600]; std::string err, note;
    for (int it = 0; it < 600000; ++it) {
        const size_t n = (rng() % 5 == 0) ? rng() % 12 : rng() % 300;
        fill(b, n, int(rng() % 3));
        const uint8_t* p = b;
        // --- МЭК
        { iec::Params pr; pr.cotSize = uint8_t(1 + rng() % 2); pr.caSize = uint8_t(1 + rng() % 2); pr.ioaSize = uint8_t(1 + rng() % 3);
          iec::Asdu a; iec::parse(p, n, pr, a, err);
          if (n > 2) { uint8_t c[600]; std::memcpy(c, b, n); c[0] = uint8_t(1 + rng() % 127); c[1] = uint8_t(rng()); iec::parse(c, n, pr, a, err); }
          iec::ApduAssembler aa; size_t pos = 0;
          uint8_t s[600]; std::memcpy(s, b, n); if (n > 2 && rng() % 2) { s[0] = 0x68; s[1] = uint8_t(rng() % 2 ? n - 2 : rng()); }
          while (pos < n) { size_t k = 1 + rng() % 30; if (pos + k > n) k = n - pos; aa.push(s + pos, k); pos += k;
              iec::Apdu ap; bool broken = false; int guard = 0; while (aa.next(ap, broken) && !broken && ++guard < 100) {} if (broken) break; }
          iec::Ft12Assembler fa; fa.setAddressSize(int(rng() % 3)); pos = 0;
          std::memcpy(s, b, n); if (n > 5 && rng() % 2) { s[0] = 0x68; s[1] = s[2] = uint8_t(rng() % 2 ? n - 6 : rng()); s[3] = 0x68; s[n - 1] = 0x16; }
          else if (n > 4 && rng() % 2) { s[0] = 0x10; s[n - 1] = 0x16; }
          while (pos < n) { size_t k = 1 + rng() % 30; if (pos + k > n) k = n - pos; fa.push(s + pos, k); pos += k;
              iec::Ft12Frame f; int guard = 0; while (fa.next(f, note) && ++guard < 100) {} }
        }
        // --- M-Bus
        { mbus::Header h; mbus::parseHeader(p, n, h, err);
          mbus::Selection sel; mbus::parseSelection(p, n, sel);
          std::vector<mbus::Record> recs; bool more = false; std::vector<uint8_t> mfr; mbus::parseRecords(p, n, recs, more, mfr, err);
          mbus::Telegram t; mbus::parseResponse(uint8_t(rng() % 2 ? 0x72 : rng()), p, n, t, err);
          bool ok = false; mbus::bcdDecode(p, n > 8 ? 8 : n, ok);
          if (n >= 6) { mbus::DateTime dt; mbus::decodeTypeF(p, dt); mbus::decodeTypeG(p, dt); } }
        // --- BACnet
        { uint8_t func = 0; size_t off = 0; bac::Npdu np; bac::Apdu ap;
          bac::parseNpdu(p, n, np, off); bac::parseApdu(p, n, ap);
          bac::WhoIs w; bac::decWhoIs(p, n, w); bac::IAm ia; bac::decIAm(p, n, ia);
          bac::ReadProp rp; bac::decReadProp(p, n, rp); bac::ReadPropAck ra; bac::decReadPropAck(p, n, ra);
          bac::WriteProp wp; bac::decWriteProp(p, n, wp);
          std::vector<bac::ReadAccessSpec> specs; bac::decRpm(p, n, specs);
          std::vector<bac::ReadAccessResult> res; bac::decRpmAck(p, n, res);
          bac::SubscribeCov sc; bac::decSubscribeCov(p, n, sc); bac::CovNotification cn; bac::decCovNotification(p, n, cn);
          bac::ErrorInfo ei; bac::decError(p, n, ei);
          uint8_t s[600]; std::memcpy(s, b, n); if (n > 4) { s[0] = 0x81; s[1] = uint8_t(rng() % 2 ? 0x0A : 0x0B); s[2] = uint8_t(n >> 8); s[3] = uint8_t(n); }
          bac::packetText(s, n); (void)func; }
        // --- EtherNet/IP
        { eip::Header h; eip::parseHeader(p, n, h); uint16_t v = 0, fl = 0; eip::parseRegisterSession(p, n, v, fl);
          std::vector<eip::CpfItem> items; eip::parseCpf(p, n, items);
          eip::Bytes cip; eip::parseSendRRData(p, n, cip); uint32_t cid = 0; uint16_t seq = 0; eip::parseSendUnitData(p, n, cid, seq, cip);
          eip::Identity id; eip::parseListIdentity(p, n, id);
          eip::Path path; eip::parsePath(p, n, path); eip::pathText(p, n);
          eip::Request rq; eip::decRequest(p, n, rq); eip::Response rs; eip::decResponse(p, n, rs);
          eip::Bytes emb, route; eip::parseUnconnectedSend(p, n, emb, route);
          std::vector<eip::Bytes> parts; eip::parseMultiple(p, n, parts);
          std::vector<uint16_t> attrs; eip::parseAttrListData(p, n, attrs);
          double d = 0; eip::decodeValue(uint16_t(0xC1 + rng() % 0x20), p, n, d); eip::valueText(uint16_t(0xC1 + rng() % 0x20), p, n);
          std::vector<eip::SymbolEntry> syms; eip::parseSymbolList(p, n, syms);
          eip::CipValue cv; eip::parseTagValue(p, n, cv);
          uint8_t s[600]; std::memcpy(s, b, n); if (n >= 24) { s[2] = uint8_t(n - 24); s[3] = 0; s[0] = uint8_t(rng() % 2 ? 0x6F : 0x70); s[1] = 0; }
          eip::packetText(s, n); }
    }
    std::puts("кодеки: без замечаний санитайзеров");
    return 0;
}
