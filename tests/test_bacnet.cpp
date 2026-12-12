// Тесты BACnet: кодирование тегов, BVLL, NPDU, APDU, службы базового набора,
// модель объектов с массивом приоритетов и привязкой к Modbus, сохранение.
//
// Контрольные последовательности выписаны по правилам кодирования (раздел 20
// стандарта) и сверены по отдельности: Who-Is без диапазона — 8 октетов
// 81 0B 00 08 01 00 10 08; I-Am прибора 1234 — 02 00 04 D2 в ObjectId
// (тип 8 << 22 | 1234) и 05 C4 в Unsigned (1476).
#include "../src/core/datamodel.h"
#include "../src/core/bacobject.h"
#include "../src/config/project_io.h"
#include "../src/proto/bacnet/baccodec.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mb;
using namespace mb::bac;

static int g_total = 0, g_fail = 0;

static void check(bool ok, const char* file, int line, const char* fmt, ...) {
    ++g_total;
    if (ok) return;
    ++g_fail;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::printf("  FAIL %s:%d  %s\n", file, line, msg);
}
#define CHECK(cond, ...) check((cond), __FILE__, __LINE__, __VA_ARGS__)

static std::string hex(const Bytes& b) {
    std::string s;
    char t[4];
    for (uint8_t x : b) {
        std::snprintf(t, sizeof(t), "%02X ", x);
        s += t;
    }
    if (!s.empty()) s.pop_back();
    return s;
}

static bool same(const Bytes& b, std::initializer_list<uint8_t> want) {
    return b == Bytes(want);
}

// ------------------------------------------------------------------ Теги ----
static void testTags() {
    std::printf("Теги: прикладные и контекстные\n");
    Bytes b;
    appUnsigned(b, 0);      CHECK(same(b, {0x21, 0x00}), "Unsigned 0: %s", hex(b).c_str());
    b.clear(); appUnsigned(b, 1476);   CHECK(same(b, {0x22, 0x05, 0xC4}), "Unsigned 1476: %s", hex(b).c_str());
    b.clear(); appUnsigned(b, 70000);  CHECK(same(b, {0x23, 0x01, 0x11, 0x70}), "Unsigned 70000: %s", hex(b).c_str());
    b.clear(); appSigned(b, -1);       CHECK(same(b, {0x31, 0xFF}), "Signed -1: %s", hex(b).c_str());
    b.clear(); appSigned(b, 128);      CHECK(same(b, {0x32, 0x00, 0x80}), "Signed 128: %s", hex(b).c_str());
    b.clear(); appSigned(b, -129);     CHECK(same(b, {0x32, 0xFF, 0x7F}), "Signed -129: %s", hex(b).c_str());
    b.clear(); appReal(b, 100.0f);     CHECK(same(b, {0x44, 0x42, 0xC8, 0x00, 0x00}), "Real 100: %s", hex(b).c_str());
    b.clear(); appBool(b, true);       CHECK(same(b, {0x11}), "Boolean TRUE: %s", hex(b).c_str());
    b.clear(); appNull(b);             CHECK(same(b, {0x00}), "Null: %s", hex(b).c_str());
    b.clear(); appEnum(b, 3);          CHECK(same(b, {0x91, 0x03}), "Enumerated 3: %s", hex(b).c_str());
    b.clear(); appObjId(b, objId(OT_DEVICE, 1234));
    CHECK(same(b, {0xC4, 0x02, 0x00, 0x04, 0xD2}), "ObjectId device 1234: %s", hex(b).c_str());
    b.clear(); appBits(b, {false, false, false, true});
    CHECK(same(b, {0x82, 0x04, 0x10}), "statusFlags outOfService: %s", hex(b).c_str());
    b.clear(); appString(b, "AB");     CHECK(same(b, {0x73, 0x00, 0x41, 0x42}), "строка «AB»: %s", hex(b).c_str());
    b.clear(); appString(b, std::string(20, 'x'));
    CHECK(b.size() == 23 && b[0] == 0x75 && b[1] == 21 && b[2] == 0, "длинная строка: LVT 5 и длина 21");
    b.clear(); appString(b, std::string(300, 'y'));
    CHECK(b[0] == 0x75 && b[1] == 254 && b[2] == 0x01 && b[3] == 0x2D, "строка 300: длина двумя октетами");
    const uint8_t day[4] = {126, 9, 23, 3};
    b.clear(); appDate(b, day);        CHECK(same(b, {0xA4, 126, 9, 23, 3}), "дата: %s", hex(b).c_str());
    b.clear(); ctxUnsigned(b, 1, 85);  CHECK(same(b, {0x19, 0x55}), "контекстный [1] 85: %s", hex(b).c_str());
    b.clear(); ctxUnsigned(b, 20, 1);  CHECK(same(b, {0xF9, 0x14, 0x01}), "контекстный [20]: %s", hex(b).c_str());
    b.clear(); encOpen(b, 3); encClose(b, 3);
    CHECK(same(b, {0x3E, 0x3F}), "открывающий и закрывающий [3]: %s", hex(b).c_str());
    b.clear(); encOpen(b, 20);         CHECK(same(b, {0xFE, 0x14}), "открывающий [20]: %s", hex(b).c_str());

    // Разбор того же обратно.
    Bytes all;
    appUnsigned(all, 1476);
    appSigned(all, -129);
    appReal(all, -2.5f);
    appBool(all, false);
    appString(all, "Привет");
    appBits(all, {true, false, true});
    appObjId(all, objId(OT_ANALOG_INPUT, 7));
    appDouble(all, 1.0 / 3.0);
    std::vector<AppValue> vs;
    CHECK(decodeValues(all, vs) && vs.size() == 8, "восемь значений разобраны");
    if (vs.size() == 8) {
        CHECK(vs[0].tag == AT_UNSIGNED && vs[0].u == 1476, "Unsigned");
        CHECK(vs[1].tag == AT_SIGNED && vs[1].i == -129, "Signed");
        CHECK(vs[2].tag == AT_REAL && vs[2].r == -2.5, "Real");
        CHECK(vs[3].tag == AT_BOOL && !vs[3].b, "Boolean");
        CHECK(vs[4].tag == AT_STRING && vs[4].s == "Привет", "строка UTF-8");
        CHECK(vs[5].bits.size() == 3 && vs[5].bits[0] && !vs[5].bits[1] && vs[5].bits[2], "строка битов");
        CHECK(vs[6].u == objId(OT_ANALOG_INPUT, 7), "ObjectId");
        CHECK(std::fabs(vs[7].r - 1.0 / 3.0) < 1e-15, "Double");
    }
    // Контекстное внутри — это не список прикладных значений.
    Bytes ctx;
    ctxUnsigned(ctx, 0, 5);
    CHECK(!decodeValues(ctx, vs), "контекстный тег в списке значений — отказ");
    // Обрезанное значение.
    Bytes cut = {0x44, 0x42, 0xC8};
    CHECK(!decodeValues(cut, vs), "обрезанный Real — отказ");
}

// ------------------------------------------------------- BVLL и NPDU --------
static void testBvllNpdu() {
    std::printf("BVLL и NPDU\n");
    Bytes np;
    Npdu n;
    buildNpdu(np, n);
    Bytes apdu;
    apduUnconfirmed(apdu, SU_WHO_IS);
    np.insert(np.end(), apdu.begin(), apdu.end());
    const Bytes who = buildBvll(BVLC_ORIGINAL_BROADCAST, np);
    CHECK(same(who, {0x81, 0x0B, 0x00, 0x08, 0x01, 0x00, 0x10, 0x08}), "Who-Is всем: %s", hex(who).c_str());

    uint8_t func = 0;
    size_t off = 0;
    uint32_t fip = 0;
    uint16_t fport = 0;
    CHECK(parseBvll(who.data(), who.size(), func, off, fip, fport) && func == BVLC_ORIGINAL_BROADCAST &&
          off == 4, "BVLL разобран");
    Bytes bad = who;
    bad[3] = 9;
    CHECK(!parseBvll(bad.data(), bad.size(), func, off, fip, fport), "длина в BVLL не сходится — отказ");
    bad = who;
    bad[0] = 0x82;
    CHECK(!parseBvll(bad.data(), bad.size(), func, off, fip, fport), "не 81h — отказ");

    const Bytes fwd = {0x81, 0x04, 0x00, 0x0E, 0xC0, 0xA8, 0x01, 0x0A, 0xBA, 0xC0,
                       0x01, 0x00, 0x10, 0x08};
    CHECK(parseBvll(fwd.data(), fwd.size(), func, off, fip, fport) && func == BVLC_FORWARDED_NPDU &&
          off == 10 && fip == 0xC0A8010A && fport == 47808, "Forwarded-NPDU: исходный адрес 192.168.1.10:47808");

    // Маршрутизация: глобальная рассылка и адрес источника.
    Npdu r;
    r.hasDst = true;
    r.dnet = 0xFFFF;
    r.hasSrc = true;
    r.snet = 5;
    r.sadr = {0x07};
    r.expectReply = true;
    Bytes rb;
    buildNpdu(rb, r);
    CHECK(same(rb, {0x01, 0x2C, 0xFF, 0xFF, 0x00, 0x00, 0x05, 0x01, 0x07, 0xFF}),
          "NPDU с DNET и SNET: %s", hex(rb).c_str());
    Npdu back;
    size_t aoff = 0;
    CHECK(parseNpdu(rb.data(), rb.size(), back, aoff) && back.hasDst && back.dnet == 0xFFFF &&
          back.dadr.empty() && back.hasSrc && back.snet == 5 && back.sadr == Bytes{0x07} &&
          back.hop == 255 && back.expectReply && aoff == rb.size(), "NPDU разобран обратно");
    const Bytes nm = {0x01, 0x80, 0x00};
    CHECK(parseNpdu(nm.data(), nm.size(), back, aoff) && back.netMsg && back.msgType == 0,
          "сетевое сообщение распознано");
    const Bytes zeroSlen = {0x01, 0x08, 0x00, 0x05, 0x00};
    CHECK(!parseNpdu(zeroSlen.data(), zeroSlen.size(), back, aoff), "SLEN = 0 — отказ");
}

// ---------------------------------------------------------------- APDU ------
static void testApdu() {
    std::printf("APDU и службы\n");
    // ReadProperty AI 0 presentValue, вызов 1.
    Bytes o;
    apduConfirmed(o, 1, SC_READ_PROPERTY, maxApduCode(1476));
    ReadProp rp;
    rp.obj = objId(OT_ANALOG_INPUT, 0);
    encReadProp(o, rp);
    CHECK(same(o, {0x00, 0x05, 0x01, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x19, 0x55}),
          "ReadProperty: %s", hex(o).c_str());
    Apdu a;
    CHECK(parseApdu(o.data(), o.size(), a) && a.type == PDU_CONFIRMED && a.invokeId == 1 &&
          a.service == SC_READ_PROPERTY && a.maxApdu == 5 && a.len == 7, "запрос разобран");
    ReadProp rp2;
    CHECK(decReadProp(a.data, a.len, rp2) && rp2.obj == rp.obj && rp2.ref.prop == PROP_PRESENT_VALUE &&
          rp2.ref.index == NO_INDEX, "поля ReadProperty");

    // Ответ 100.0.
    Bytes ack;
    apduComplexAck(ack, 1, SC_READ_PROPERTY);
    ReadPropAck ra;
    ra.obj = rp.obj;
    appReal(ra.value, 100.0f);
    encReadPropAck(ack, ra);
    CHECK(same(ack, {0x30, 0x01, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x19, 0x55, 0x3E,
                     0x44, 0x42, 0xC8, 0x00, 0x00, 0x3F}), "ComplexACK: %s", hex(ack).c_str());
    CHECK(parseApdu(ack.data(), ack.size(), a) && a.type == PDU_COMPLEX_ACK, "ComplexACK разобран");
    ReadPropAck ra2;
    CHECK(decReadPropAck(a.data, a.len, ra2) && ra2.value == ra.value, "значение из ответа");

    // Индекс массива: objectList[0].
    ReadProp ix;
    ix.obj = objId(OT_DEVICE, 1234);
    ix.ref.prop = PROP_OBJECT_LIST;
    ix.ref.index = 0;
    Bytes ib;
    encReadProp(ib, ix);
    CHECK(same(ib, {0x0C, 0x02, 0x00, 0x04, 0xD2, 0x19, 0x4C, 0x29, 0x00}), "индекс [2]: %s", hex(ib).c_str());

    // I-Am.
    Bytes iam;
    IAm i;
    i.device = objId(OT_DEVICE, 1234);
    encIAm(iam, i);
    CHECK(same(iam, {0xC4, 0x02, 0x00, 0x04, 0xD2, 0x22, 0x05, 0xC4, 0x91, 0x03, 0x21, 0x00}),
          "I-Am: %s", hex(iam).c_str());
    IAm i2;
    CHECK(decIAm(iam.data(), iam.size(), i2) && i2.device == i.device && i2.maxApdu == 1476 &&
          i2.segmentation == SEG_NONE && i2.vendor == 0, "I-Am разобран");

    // Who-Is с диапазоном.
    Bytes wb;
    WhoIs w;
    w.range = true;
    w.low = 10;
    w.high = 1000;
    encWhoIs(wb, w);
    CHECK(same(wb, {0x09, 0x0A, 0x1A, 0x03, 0xE8}), "Who-Is 10…1000: %s", hex(wb).c_str());
    WhoIs w2;
    CHECK(decWhoIs(wb.data(), wb.size(), w2) && w2.range && w2.low == 10 && w2.high == 1000, "разобран");
    CHECK(decWhoIs(nullptr, 0, w2) && !w2.range, "пустой Who-Is — всем");

    // WriteProperty с приоритетом 8.
    WriteProp wp;
    wp.obj = objId(OT_ANALOG_VALUE, 1);
    appReal(wp.value, 21.5f);
    wp.priority = 8;
    Bytes wpb;
    encWriteProp(wpb, wp);
    WriteProp wp2;
    CHECK(decWriteProp(wpb.data(), wpb.size(), wp2) && wp2.priority == 8 && wp2.value == wp.value,
          "WriteProperty с приоритетом");
    CHECK(wpb.size() >= 2 && wpb[wpb.size() - 2] == 0x49 && wpb.back() == 8, "приоритет — [4]");
    Bytes badPr = wpb;
    badPr.back() = 17;
    CHECK(!decWriteProp(badPr.data(), badPr.size(), wp2), "приоритет 17 — отказ");

    // RPM: запрос и ответ.
    ReadAccessSpec sp;
    sp.obj = objId(OT_ANALOG_INPUT, 1);
    PropRef p1, p2;
    p2.prop = PROP_STATUS_FLAGS;
    sp.props = {p1, p2};
    Bytes rpm;
    encRpm(rpm, {sp});
    CHECK(same(rpm, {0x0C, 0x00, 0x00, 0x00, 0x01, 0x1E, 0x09, 0x55, 0x09, 0x6F, 0x1F}),
          "RPM: %s", hex(rpm).c_str());
    std::vector<ReadAccessSpec> specs;
    CHECK(decRpm(rpm.data(), rpm.size(), specs) && specs.size() == 1 && specs[0].props.size() == 2,
          "RPM разобран");
    ReadAccessResult res;
    res.obj = sp.obj;
    ReadResult x1, x2;
    appReal(x1.value, 1.5f);
    x2.ref.prop = PROP_UNITS;
    x2.ok = false;
    x2.errClass = EC_PROPERTY;
    x2.errCode = ERR_UNKNOWN_PROPERTY;
    res.results = {x1, x2};
    Bytes rack;
    encRpmAckOne(rack, res);
    std::vector<ReadAccessResult> rs;
    CHECK(decRpmAck(rack.data(), rack.size(), rs) && rs.size() == 1 && rs[0].results.size() == 2 &&
          rs[0].results[0].ok && rs[0].results[0].value == x1.value && !rs[0].results[1].ok &&
          rs[0].results[1].errCode == ERR_UNKNOWN_PROPERTY, "ответ RPM с ошибкой по одному свойству");

    // SubscribeCOV и отмена.
    SubscribeCov sc;
    sc.processId = 18;
    sc.obj = objId(OT_ANALOG_INPUT, 1);
    sc.confirmed = false;
    sc.hasLifetime = true;
    sc.lifetime = 60;
    Bytes scb;
    encSubscribeCov(scb, sc);
    CHECK(same(scb, {0x09, 0x12, 0x1C, 0x00, 0x00, 0x00, 0x01, 0x29, 0x00, 0x39, 0x3C}),
          "SubscribeCOV: %s", hex(scb).c_str());
    SubscribeCov sc2;
    CHECK(decSubscribeCov(scb.data(), scb.size(), sc2) && !sc2.cancel && sc2.lifetime == 60, "разобран");
    sc.cancel = true;
    scb.clear();
    encSubscribeCov(scb, sc);
    CHECK(decSubscribeCov(scb.data(), scb.size(), sc2) && sc2.cancel, "отмена подписки");

    // Уведомление COV.
    CovNotification cn;
    cn.processId = 18;
    cn.device = objId(OT_DEVICE, 5);
    cn.obj = objId(OT_BINARY_OUTPUT, 2);
    cn.timeRemaining = 55;
    PropValue pv;
    appEnum(pv.value, 1);
    PropValue sf;
    sf.ref.prop = PROP_STATUS_FLAGS;
    appBits(sf.value, {false, false, false, false});
    cn.values = {pv, sf};
    Bytes cb;
    encCovNotification(cb, cn);
    CovNotification cn2;
    CHECK(decCovNotification(cb.data(), cb.size(), cn2) && cn2.values.size() == 2 &&
          cn2.obj == cn.obj && cn2.timeRemaining == 55 && cn2.values[0].value == pv.value,
          "уведомление COV туда и обратно");

    // Error, Reject, Abort.
    Bytes eb;
    apduError(eb, 7, SC_READ_PROPERTY, EC_OBJECT, ERR_UNKNOWN_OBJECT);
    CHECK(same(eb, {0x50, 0x07, 0x0C, 0x91, 0x01, 0x91, 0x1F}), "Error: %s", hex(eb).c_str());
    CHECK(parseApdu(eb.data(), eb.size(), a) && a.type == PDU_ERROR, "Error разобран");
    ErrorInfo ei;
    CHECK(decError(a.data, a.len, ei) && ei.cls == EC_OBJECT && ei.code == ERR_UNKNOWN_OBJECT,
          "класс и код ошибки");
    Bytes rj;
    apduReject(rj, 7, REJ_UNRECOGNIZED_SERVICE);
    CHECK(same(rj, {0x60, 0x07, 0x09}), "Reject: %s", hex(rj).c_str());
    Bytes ab;
    apduAbort(ab, 7, true, ABORT_SEGMENTATION_NOT_SUPPORTED);
    CHECK(same(ab, {0x71, 0x07, 0x04}), "Abort от сервера: %s", hex(ab).c_str());
    CHECK(parseApdu(ab.data(), ab.size(), a) && a.srv && a.reason == 4, "Abort разобран");
    CHECK(maxApduFromCode(5) == 1476 && maxApduFromCode(3) == 480 && maxApduCode(1476) == 5 &&
          maxApduCode(500) == 3, "коды длины APDU");

    // Расшифровка для монитора.
    const std::string t = packetText(std::vector<uint8_t>({0x81, 0x0B, 0x00, 0x08, 0x01, 0x00, 0x10, 0x08}).data(), 8);
    CHECK(t.find("Who-Is") != std::string::npos, "в мониторе видно Who-Is: %s", t.c_str());
}

// --------------------------------------------------------------- Модель -----
static void testModel() {
    std::printf("Модель объектов: массив приоритетов, привязка, проверки\n");
    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 10);
    BacObject ao;
    ao.type = OT_ANALOG_OUTPUT;
    ao.instance = 1;
    ao.name = "Клапан";
    ao.relinquishDefault = 10.0;
    ao.bind.enabled = true;
    ao.bind.table = TBL_HOLDING;
    ao.bind.address = 2;
    ao.bind.scale = 0.1;
    uint32_t code = 0;
    CHECK(bacIsCommandable(ao), "AO командуем всегда");
    CHECK(bacWritePresent(d, ao, 55.0, false, 8, code), "запись с приоритетом 8");
    CHECK(d.holding.get(2) == 550, "в регистр ушло 550 (×0.1 = 55): %u", unsigned(d.holding.get(2)));
    CHECK(bacActivePriority(ao) == 8, "действует приоритет 8");
    CHECK(bacWritePresent(d, ao, 30.0, false, 12, code), "запись с приоритетом 12");
    CHECK(bacPresentValue(d, ao) == 55.0, "12 ниже 8 — значение прежнее");
    CHECK(bacWritePresent(d, ao, 0, true, 8, code), "отпустили 8");
    CHECK(bacPresentValue(d, ao) == 30.0 && d.holding.get(2) == 300, "действует 12: 30");
    CHECK(bacWritePresent(d, ao, 0, true, 12, code), "отпустили 12");
    CHECK(bacActivePriority(ao) == 0 && d.holding.get(2) == 100, "всё отпущено — значение по умолчанию 10");
    d.holding.set(2, 777);
    CHECK(bacPresentValue(d, ao) == 77.7 || std::fabs(bacPresentValue(d, ao) - 77.7) < 1e-9,
          "регистр поменял кто-то другой — объект показывает регистр");

    BacObject ai;
    ai.type = OT_ANALOG_INPUT;
    ai.name = "T";
    ai.value = 5;
    CHECK(!bacWritePresent(d, ai, 1, false, 0, code) && code == ERR_WRITE_ACCESS_DENIED,
          "вход в работе не пишется");
    ai.outOfService = true;
    CHECK(bacWritePresent(d, ai, 42, false, 0, code) && bacPresentValue(d, ai) == 42,
          "вход вне работы — пишется");
    CHECK(!bacWritePresent(d, ai, 0, true, 0, code) && code == ERR_INVALID_DATA_TYPE,
          "NULL некомандуемому — неверный тип");

    BacObject bv;
    bv.type = OT_BINARY_VALUE;
    bv.name = "Флаг";
    CHECK(!bacWritePresent(d, bv, 2, false, 0, code) && code == ERR_VALUE_OUT_OF_RANGE, "двоичному 2 — вне диапазона");
    CHECK(bacWritePresent(d, bv, 1, false, 0, code) && bacPresentValue(d, bv) == 1, "двоичному 1");
    CHECK(bacValueText(bv, 1).find("Вкл") != std::string::npos, "подпись состояния");

    BacObject ms;
    ms.type = OT_MULTISTATE_VALUE;
    ms.name = "Режим";
    ms.states = 3;
    ms.relinquishDefault = 1;
    CHECK(!bacWritePresent(d, ms, 4, false, 0, code), "многопозиционному 4 из 3 — отказ");
    CHECK(!bacWritePresent(d, ms, 1.5, false, 0, code), "дробное состояние — отказ");
    CHECK(bacWritePresent(d, ms, 3, false, 0, code) && bacPresentValue(d, ms) == 3, "состояние 3");

    BacObjectTable t;
    t.add(ao);
    BacObject dup = ao;
    CHECK(!bacObjectCheck(t, dup, -1).empty(), "такой же тип и номер — отказ");
    dup.instance = 2;
    CHECK(!bacObjectCheck(t, dup, -1).empty(), "такое же имя — отказ");
    dup.name = "Клапан 2";
    CHECK(bacObjectCheck(t, dup, -1).empty(), "другой номер и имя — годится");
    CHECK(t.nextInstance(OT_ANALOG_OUTPUT) == 2, "следующий свободный номер");
    ms.stateText = {"a", "b"};
    CHECK(!bacObjectCheck(t, ms, -1).empty(), "подписей меньше, чем состояний — отказ");

    BacObjectTable tp;
    bacApplyTemplate(0, tp);
    bool ok = !tp.empty();
    for (size_t i = 0; i < tp.size(); ++i) ok = ok && bacObjectCheck(tp, tp.at(i), int(i)).empty();
    CHECK(ok, "шаблон «%s» проходит проверку", bacTemplateNames()[0]);
    bacApplyTemplate(1, tp);
    ok = !tp.empty();
    for (size_t i = 0; i < tp.size(); ++i) ok = ok && bacObjectCheck(tp, tp.at(i), int(i)).empty();
    CHECK(ok, "шаблон «%s» проходит проверку", bacTemplateNames()[1]);
}

// ---------------------------------------------------------- Файл проекта ----
static void testProjectFile() {
    std::printf("BACnet в файле проекта\n");
    Project p;
    {
        p.links.clear();
        p.addDefaultLink();
        LinkConfig& l = p.links.back();
        l.kind = LINK_UDP;
        l.protocol = PROTO_BACNET;
        l.net.port = 47809;
        l.bacnet.broadcast = "192.168.1.255";
        l.bacnet.broadcastPort = 47808;
        l.bacnet.useCov = true;
        l.bacnet.covLifetimeS = 120;
        p.addDefaultDevice(l.id);
        SlaveDevice* d = p.devices.back().get();
        d->bacnet.instance = 260001;
        d->bacnet.vendorName = "Тест";
        d->bacnet.ip = "10.0.0.5";
        d->bacnet.net = 7;
        d->bacnet.mac = {0x0A, 0x0B};
        bacApplyTemplate(0, d->bacObjects);
        d->bacObjects.at(0).bind.enabled = true;
        d->bacObjects.at(0).bind.address = 3;
        d->bacObjects.at(0).bind.scale = 0.5;
    }
    // Имя латиницей: ниже файл читается через std::fopen, а он в Windows не
    // принимает путь в UTF-8 — проверка схемы падала, не открыв файла.
    const std::string path = "test_bacnet_tmp.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранено: %s", err.c_str());
    {
        FILE* f = std::fopen(path.c_str(), "rb");
        std::string text;
        char buf[4096];
        size_t n;
        while (f && (n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        if (f) std::fclose(f);
        CHECK(text.find("\"version\": 7") != std::string::npos ||
              text.find("\"version\":7") != std::string::npos, "схема 7");
    }
    Project q;
    CHECK(loadProjectFile(q, path, err), "загружено: %s", err.c_str());
    std::remove(path.c_str());
    if (q.links.empty() || q.devices.empty()) return;
    const LinkConfig& l = q.links.back();
    CHECK(l.protocol == PROTO_BACNET && l.kind == LINK_UDP && l.net.port == 47809, "канал BACnet/IP на UDP");
    CHECK(l.bacnet.broadcast == "192.168.1.255" && l.bacnet.useCov && l.bacnet.covLifetimeS == 120,
          "настройки BACnet канала");
    const SlaveDevice* d = q.devices.back().get();
    CHECK(d->bacnet.instance == 260001 && d->bacnet.vendorName == "Тест" && d->bacnet.ip == "10.0.0.5" &&
          d->bacnet.net == 7 && d->bacnet.mac == std::vector<uint8_t>({0x0A, 0x0B}), "объект Device");
    const SlaveDevice* src = p.devices.back().get();
    CHECK(d->bacObjects.size() == src->bacObjects.size(), "объектов столько же: %u",
          unsigned(d->bacObjects.size()));
    bool same = d->bacObjects.size() == src->bacObjects.size();
    for (size_t i = 0; same && i < d->bacObjects.size(); ++i) {
        const BacObject& a = d->bacObjects.at(i);
        const BacObject& b = src->bacObjects.at(i);
        same = a.type == b.type && a.instance == b.instance && a.name == b.name &&
               a.units == b.units && a.commandable == b.commandable &&
               a.stateText == b.stateText && a.activeText == b.activeText &&
               a.relinquishDefault == b.relinquishDefault && a.bind.enabled == b.bind.enabled;
    }
    CHECK(same, "объекты совпадают поле в поле");
    CHECK(d->bacObjects.at(0).bind.enabled && d->bacObjects.at(0).bind.address == 3 &&
          d->bacObjects.at(0).bind.scale == 0.5, "привязка к Modbus сохранилась");
}

int main() {
    std::printf("=== Тесты BACnet ===\n");
    testTags();
    testBvllNpdu();
    testApdu();
    testModel();
    testProjectFile();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
