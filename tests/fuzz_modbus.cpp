// Проверка на случайных данных. Сборка под Linux (из каталога tests):
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined fuzz_modbus.cpp ../src/core/{crc,types,pdu,framer,datamodel,tag,traffic,event,iecpoint,mbusrecord,bacobject,eippoint}.cpp \\
//       ../src/proto/iec/{asdu,apci}.cpp ../src/proto/mbus/mbuscodec.cpp ../src/proto/bacnet/baccodec.cpp ../src/proto/eip/eipcodec.cpp -o fuzz_modbus -lpthread
// Замечаний санитайзеров быть не должно.
// Случайные и испорченные кадры в сборщик кадров, обработчик слейва и разбор ответа мастера.
#include "../src/core/framer.h"
#include "../src/core/pdu.h"
#include "../src/core/datamodel.h"
#include "../src/core/crc.h"
#include <cstdio>
#include <random>
using namespace mb;
int main() {
    std::mt19937 rng(12345);
    SlaveDevice dev;
    dev.defineBlock(TBL_HOLDING, 0, 200); dev.defineBlock(TBL_COIL, 0, 200);
    dev.defineBlock(TBL_INPUT, 0, 50); dev.defineBlock(TBL_DISCRETE, 0, 50);
    unsigned long long frames = 0, resp = 0, exc = 0;
    const uint8_t fcs[] = {1,2,3,4,5,6,7,8,11,12,15,16,17,20,21,22,23,24,43,0x81,0x83,99};
    for (int iter = 0; iter < 400000; ++iter) {
        // 1. PDU в слейв: случайный код функции из списка и случайный хвост
        uint8_t pdu[300]; size_t len = 1 + rng() % 260;
        for (size_t i = 0; i < len; ++i) pdu[i] = uint8_t(rng());
        pdu[0] = fcs[rng() % (sizeof(fcs))];
        if (rng() % 3 == 0 && len > 5) { pdu[1] = 0; pdu[2] = uint8_t(rng() % 250); pdu[3] = 0; pdu[4] = uint8_t(rng() % 130); }
        if (rng() % 4 == 0) len = 1 + rng() % 14;
        dev.strictAddress = (rng() & 1);
        SlaveResult r = slaveProcess(dev, pdu, len, (rng() % 16) == 0);
        ++frames; if (r.respond) ++resp; if (r.exception) ++exc;
        // 2. ответ слейва (или мусор) в разбор мастера
        if (r.respond && r.pdu.len) parseResponse(r.pdu.data, r.pdu.len, pdu, len);
        uint8_t junk[300]; size_t jl = rng() % 260;
        for (size_t i = 0; i < jl; ++i) junk[i] = uint8_t(rng());
        if (jl) { junk[0] = pdu[0]; parseResponse(junk, jl, pdu, len); }
        // 3. сборщик кадров: все режимы и роли, кусками
        FrameAssembler fa;
        const Mode m = Mode(rng() % 3); const Role role = (rng() & 1) ? ROLE_SLAVE : ROLE_MASTER;
        fa.configure(m, role);
        uint8_t adu[kMaxAduAscii + 16]; uint16_t al = buildAdu(m, uint8_t(rng()), uint16_t(rng()), pdu, uint16_t(len > kMaxPdu ? kMaxPdu : len), adu);
        if (rng() % 3 == 0 && al) adu[rng() % al] ^= uint8_t(1u << (rng() % 8));     // порча
        if (rng() % 5 == 0 && al > 2) al = uint16_t(rng() % al);                       // обрыв
        size_t pos = 0;
        while (pos < al) {
            size_t n = 1 + rng() % 40; if (pos + n > al) n = al - pos;
            fa.push(adu + pos, n); pos += n;
            if (rng() % 4 == 0) fa.onGap();
            Frame f; while (fa.next(f)) { if (f.crcOk && f.lenOk && f.pdu && role == ROLE_SLAVE) slaveProcess(dev, f.pdu, f.pduLen, f.unit == 0); }
        }
        fa.onGap(); Frame f; while (fa.next(f)) {}
        if (m == MODE_RTU && al >= 2) rtuExpectedLen(adu, rng() % (al + 1), role);
    }
    std::printf("кадров %llu, ответов %llu, исключений %llu\n", frames, resp, exc);
    return 0;
}
