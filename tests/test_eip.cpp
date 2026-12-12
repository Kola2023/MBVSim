// Тесты EtherNet/IP: инкапсуляция, CPF, EPATH, Message Router, Unconnected_Send,
// Multiple_Service_Packet, типы данных CIP и службы Logix.
//
// Контрольные последовательности выписаны по раскладкам из
// docs/dev/ethernetip-facts.md и посчитаны вручную, например:
//   RegisterSession — 24 октета заголовка (65 00, длина 04 00, нули) и данные
//   01 00 00 00 (версия 1, флаги 0);
//   путь к атрибуту 7 экземпляра 1 класса 1 — 20 01 24 01 30 07;
//   Read Tag «Tag» — 4C 03 91 03 54 61 67 00 01 00 (размер пути 3 слова).
#include "../src/core/datamodel.h"
#include "../src/core/eippoint.h"
#include "../src/config/project_io.h"
#include "../src/proto/eip/eipcodec.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mb;
using namespace mb::eip;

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

// ------------------------------------------------------- Инкапсуляция -------
static void testHeader() {
    std::printf("Инкапсуляция: заголовок, RegisterSession\n");
    const Bytes p = packet(CMD_REGISTER_SESSION, 0, registerSessionData());
    CHECK(p.size() == HEADER_SIZE + 4, "длина пакета RegisterSession: %u", unsigned(p.size()));
    CHECK(same(p, {0x65, 0x00, 0x04, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
                   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                   0x01, 0x00, 0x00, 0x00}),
          "RegisterSession: %s", hex(p).c_str());

    Header h;
    CHECK(parseHeader(p.data(), p.size(), h), "заголовок разобран");
    CHECK(h.command == CMD_REGISTER_SESSION && h.length == 4 && h.session == 0 &&
          h.status == ENCAP_OK && h.options == 0, "поля заголовка");
    CHECK(!parseHeader(p.data(), 23, h), "23 октета — не заголовок");

    uint16_t ver = 0, flags = 9;
    CHECK(parseRegisterSession(p.data() + HEADER_SIZE, 4, ver, flags) && ver == 1 && flags == 0,
          "версия и флаги RegisterSession: %u/%u", unsigned(ver), unsigned(flags));

    // Контекст отправителя возвращается эхом, сессия и команда — те же.
    Header req = h;
    for (int i = 0; i < 8; ++i) req.context[i] = uint8_t(0xA0 + i);
    req.session = 0x12345678;
    const Bytes r = reply(req, Bytes{}, ENCAP_BAD_SESSION);
    Header back;
    CHECK(parseHeader(r.data(), r.size(), back), "ответ разобран");
    CHECK(back.command == CMD_REGISTER_SESSION && back.session == 0x12345678 &&
          back.status == ENCAP_BAD_SESSION && back.length == 0, "поля ответа");
    CHECK(std::memcmp(back.context, req.context, 8) == 0, "контекст возвращён эхом");
    CHECK(r[8] == 0x64 && r[9] == 0x00, "статус 0x0064 младшим октетом вперёд: %s",
          hex(r).c_str());
}

static void testCpf() {
    std::printf("CPF: SendRRData и SendUnitData\n");
    const Bytes cip = {0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x07};
    const Bytes d = sendRRData(cip, 10);
    CHECK(same(d, {0x00, 0x00, 0x00, 0x00, 0x0A, 0x00,
                   0x02, 0x00,
                   0x00, 0x00, 0x00, 0x00,
                   0xB2, 0x00, 0x08, 0x00,
                   0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x07}),
          "SendRRData: %s", hex(d).c_str());
    Bytes got;
    CHECK(parseSendRRData(d.data(), d.size(), got) && got == cip, "CIP обратно: %s",
          hex(got).c_str());
    // Смещение CIP от начала пакета — 40 октетов (24 заголовка + 16).
    const Bytes full = packet(CMD_SEND_RR_DATA, 1, d);
    CHECK(full.size() == 40 + cip.size() && full[40] == 0x0E, "CIP начинается с 40-го октета");

    const Bytes u = sendUnitData(0x1A2B3C4D, 7, cip);
    CHECK(same(u, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                   0x02, 0x00,
                   0xA1, 0x00, 0x04, 0x00, 0x4D, 0x3C, 0x2B, 0x1A,
                   0xB1, 0x00, 0x0A, 0x00, 0x07, 0x00,
                   0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x07}),
          "SendUnitData: %s", hex(u).c_str());
    uint32_t id = 0;
    uint16_t seq = 0;
    got.clear();
    CHECK(parseSendUnitData(u.data(), u.size(), id, seq, got) && id == 0x1A2B3C4D && seq == 7 &&
          got == cip, "SendUnitData обратно: 0x%08X №%u", unsigned(id), unsigned(seq));

    std::vector<CpfItem> items;
    CHECK(!parseCpf(d.data() + 6, 5, items), "обрезанный CPF отвергнут");
}

static void testListIdentity() {
    std::printf("ListIdentity и ListServices\n");
    Identity id;
    id.ip = 0xC0A80164;        // 192.168.1.100
    id.port = TCP_PORT;
    id.vendor = 1271;
    id.deviceType = 12;
    id.productCode = 65;
    id.major = 2;
    id.minor = 7;
    id.status = 0x0030;
    id.serial = 0x00ABCDEF;
    id.product = "MBVSim";
    id.state = 3;
    const Bytes d = listIdentityData(id);
    // 2 счётчик + 2 тип + 2 длина + тело (34 + длина имени).
    CHECK(d.size() == 6 + 34 + id.product.size(), "длина ответа: %u", unsigned(d.size()));
    CHECK(d[0] == 1 && d[1] == 0, "счётчик элементов 1");
    CHECK(d[2] == 0x0C && d[3] == 0x00, "тип элемента 0x000C");
    CHECK(d[4] == uint8_t(34 + id.product.size()) && d[5] == 0, "длина элемента");
    // sockaddr — сетевой порядок: family 00 02, порт AF 12 (44818), адрес C0 A8 01 64.
    CHECK(d[6] == 0x01 && d[7] == 0x00, "версия инкапсуляции 1");
    CHECK(d[8] == 0x00 && d[9] == 0x02, "sin_family в сетевом порядке: %02X %02X", d[8], d[9]);
    CHECK(d[10] == 0xAF && d[11] == 0x12, "sin_port 44818 в сетевом порядке: %02X %02X",
          d[10], d[11]);
    CHECK(d[12] == 0xC0 && d[13] == 0xA8 && d[14] == 0x01 && d[15] == 0x64, "sin_addr");
    for (int i = 0; i < 8; ++i) CHECK(d[16 + i] == 0, "sin_zero[%d]", i);
    CHECK(d[24] == 0xF7 && d[25] == 0x04, "Vendor ID 1271 младшим вперёд: %02X %02X", d[24], d[25]);

    Identity back;
    CHECK(parseListIdentity(d.data(), d.size(), back), "ответ разобран");
    CHECK(back.ip == id.ip && back.port == id.port && back.vendor == id.vendor &&
          back.deviceType == id.deviceType && back.productCode == id.productCode &&
          back.major == id.major && back.minor == id.minor && back.status == id.status &&
          back.serial == id.serial && back.product == id.product && back.state == id.state,
          "поля совпали: «%s» №%u", back.product.c_str(), unsigned(back.serial));
    CHECK(!parseListIdentity(d.data(), 20, back), "обрезанный ответ отвергнут");

    const Bytes s = listServicesData();
    CHECK(s.size() == 6 + 20, "длина ListServices: %u", unsigned(s.size()));
    CHECK(s[2] == 0x00 && s[3] == 0x01, "тип элемента 0x0100");
    CHECK(s[8] == 0x20 && s[9] == 0x00, "флаг CIP over TCP 0x0020");
    CHECK(std::memcmp(s.data() + 10, "Communications", 14) == 0, "имя службы");
    CHECK(s[24] == 0 && s[25] == 0, "имя дополнено нулями до 16 октетов");
}

// --------------------------------------------------------------- EPATH ------
static void testPath() {
    std::printf("EPATH: логические сегменты, символьные имена, маршрут\n");
    CHECK(same(pathTo(CLASS_IDENTITY, 1, IDENT_PRODUCT_NAME), {0x20, 0x01, 0x24, 0x01, 0x30, 0x07}),
          "класс 1, экз. 1, атр. 7: %s", hex(pathTo(1, 1, 7)).c_str());
    CHECK(same(pathTo(CLASS_MSG_ROUTER, 1), {0x20, 0x02, 0x24, 0x01}), "Message Router");
    CHECK(same(pathTo(CLASS_CONN_MGR, 1), {0x20, 0x06, 0x24, 0x01}), "Connection Manager");
    CHECK(same(pathTo(CLASS_SYMBOL, 0x1234), {0x20, 0x6B, 0x25, 0x00, 0x34, 0x12}),
          "16-битный экземпляр: %s", hex(pathTo(0x6B, 0x1234)).c_str());

    Bytes b;
    pathClass(b, 0x0100);
    CHECK(same(b, {0x21, 0x00, 0x00, 0x01}), "16-битный класс: %s", hex(b).c_str());
    b.clear();
    pathMember(b, 0x12345678);
    CHECK(same(b, {0x2A, 0x00, 0x78, 0x56, 0x34, 0x12}), "32-битный член: %s", hex(b).c_str());
    b.clear();
    pathAttribute(b, 0x0101);
    CHECK(same(b, {0x31, 0x00, 0x01, 0x01}), "16-битный атрибут: %s", hex(b).c_str());

    CHECK(same(routeBackplane(0), {0x01, 0x00}), "маршрут: плата, слот 0");
    CHECK(same(routeBackplane(3), {0x01, 0x03}), "маршрут: плата, слот 3");

    std::string why;
    CHECK(pathTag("Tag", b, why) && same(b, {0x91, 0x03, 'T', 'a', 'g', 0x00}),
          "тег Tag: %s (%s)", hex(b).c_str(), why.c_str());
    CHECK(pathTag("Pres", b, why) && same(b, {0x91, 0x04, 'P', 'r', 'e', 's'}),
          "чётное имя без дополнения: %s", hex(b).c_str());
    CHECK(pathTag("Tag[3]", b, why) &&
          same(b, {0x91, 0x03, 'T', 'a', 'g', 0x00, 0x28, 0x03}),
          "тег с индексом: %s", hex(b).c_str());
    CHECK(pathTag("Arr[1,2]", b, why) &&
          same(b, {0x91, 0x03, 'A', 'r', 'r', 0x00, 0x28, 0x01, 0x28, 0x02}),
          "двумерный индекс: %s", hex(b).c_str());
    CHECK(pathTag("Program:Main.Tag", b, why) &&
          same(b, {0x91, 0x0C, 'P', 'r', 'o', 'g', 'r', 'a', 'm', ':', 'M', 'a', 'i', 'n',
                   0x91, 0x03, 'T', 'a', 'g', 0x00}),
          "программный тег: %s", hex(b).c_str());
    CHECK(pathTag("S.M[300]", b, why) &&
          same(b, {0x91, 0x01, 'S', 0x00, 0x91, 0x01, 'M', 0x00, 0x29, 0x00, 0x2C, 0x01}),
          "индекс 300 — 16 бит: %s", hex(b).c_str());
    CHECK(!pathTag("", b, why), "пустое имя отвергнуто");
    CHECK(!pathTag("Tag[", b, why), "нет закрывающей скобки — отказ");
    CHECK(!pathTag("Tag[a]", b, why), "нечисловой индекс — отказ");
    CHECK(!pathTag("Tag.", b, why), "имя с точкой на конце — отказ");
    CHECK(!pathTag("Tag-1", b, why), "недопустимый символ — отказ");

    Path p;
    const Bytes raw = pathTo(CLASS_IDENTITY, 1, IDENT_SERIAL);
    CHECK(parsePath(raw.data(), raw.size(), p), "путь разобран");
    CHECK(p.hasClass && p.cls == 1 && p.hasInstance && p.instance == 1 && p.hasAttribute &&
          p.attribute == 6, "разобраны класс/экземпляр/атрибут");
    CHECK(pathText(p).find("Identity") != std::string::npos, "подпись пути: %s",
          pathText(p).c_str());

    pathTag("Program:Main.Tag[3]", b, why);
    CHECK(parsePath(b.data(), b.size(), p), "символьный путь разобран");
    CHECK(p.symbols.size() == 2 && p.symbols[0] == "Program:Main" && p.symbols[1] == "Tag" &&
          p.members.size() == 1 && p.members[0] == 3, "символьные сегменты");
    CHECK(p.tag == "Program:Main.Tag[3]", "имя тега собрано обратно: %s", p.tag.c_str());

    // Сегмент порта пропускается, путь за ним читается.
    Bytes withPort = routeBackplane(1);
    const Bytes tail = pathTo(CLASS_IDENTITY, 1);
    withPort.insert(withPort.end(), tail.begin(), tail.end());
    CHECK(parsePath(withPort.data(), withPort.size(), p) && p.hasClass && p.cls == 1,
          "путь с сегментом порта");
    // Неизвестный тип сегмента — честный отказ, а не догадка.
    CHECK(!parsePath((const uint8_t*)"\x40\x01", 2, p), "сетевой сегмент не разбирается");
    CHECK(!parsePath((const uint8_t*)"\x20", 1, p), "обрезанный логический сегмент");
}

// ------------------------------------------------------ Message Router ------
static void testMessageRouter() {
    std::printf("Message Router: запрос, ответ, статусы\n");
    const Bytes path = pathTo(CLASS_IDENTITY, 1, IDENT_PRODUCT_NAME);
    const Bytes q = request(SVC_GET_ATTR, path);
    CHECK(same(q, {0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x07}),
          "Get_Attribute_Single: %s", hex(q).c_str());
    CHECK(q[1] == 3, "размер пути в словах, не октетах: %u", unsigned(q[1]));

    Request r;
    CHECK(decRequest(q.data(), q.size(), r) && r.service == SVC_GET_ATTR && r.path == path &&
          r.data.empty(), "запрос разобран");
    CHECK(!decRequest(q.data(), 4, r), "обрезанный запрос отвергнут");

    Bytes val;
    encShortString(val, "MBVSim");
    const Bytes a = response(SVC_GET_ATTR, ST_OK, val);
    CHECK(same(a, {0x8E, 0x00, 0x00, 0x00, 0x06, 'M', 'B', 'V', 'S', 'i', 'm'}),
          "ответ: %s", hex(a).c_str());
    Response rs;
    CHECK(decResponse(a.data(), a.size(), rs) && rs.service == SVC_GET_ATTR &&
          rs.status == ST_OK && rs.data == val, "ответ разобран");

    Bytes err;
    encResponse(err, SVC_GET_ATTR, ST_ATTR_NOT_SUPPORTED, Bytes{}, {0x1234});
    CHECK(same(err, {0x8E, 0x00, 0x14, 0x01, 0x34, 0x12}), "ответ с доп. статусом: %s",
          hex(err).c_str());
    CHECK(decResponse(err.data(), err.size(), rs) && rs.status == 0x14 &&
          rs.addStatus.size() == 1 && rs.addStatus[0] == 0x1234, "доп. статус разобран");
    CHECK(!decResponse(err.data(), 5, rs), "обрезанный доп. статус отвергнут");

    CHECK(std::string(statusName(0x08)).find("не поддерж") != std::string::npos,
          "подпись 0x08: %s", statusName(0x08));
    CHECK(std::string(statusName(0x05)) == "путь не найден", "подпись 0x05: %s", statusName(0x05));
    CHECK(*statusName(0x23) == 0, "зарезервированный 0x23 без подписи");
    CHECK(statusText(0x99).find("0x99") != std::string::npos, "неизвестный статус числом: %s",
          statusText(0x99).c_str());
    CHECK(std::string(serviceName(0x4C)) == "Read Tag", "подпись 0x4C");
    CHECK(std::string(serviceName(0x52)).find("Unconnected_Send") != std::string::npos &&
          std::string(serviceName(0x52)).find("Read Tag Fragmented") != std::string::npos,
          "0x52 — обе службы названы: %s", serviceName(0x52));
}

static void testUnconnectedSend() {
    std::printf("Unconnected_Send и Multiple_Service_Packet\n");
    Bytes tag;
    std::string why;
    pathTag("Tag", tag, why);
    const Bytes emb = readTag(tag, 1);
    CHECK(same(emb, {0x4C, 0x03, 0x91, 0x03, 'T', 'a', 'g', 0x00, 0x01, 0x00}),
          "Read Tag: %s", hex(emb).c_str());

    const Bytes us = unconnectedSend(emb, routeBackplane(0));
    CHECK(same(us, {0x52, 0x02, 0x20, 0x06, 0x24, 0x01,
                    0x0A, 0x0E, 0x0A, 0x00,
                    0x4C, 0x03, 0x91, 0x03, 'T', 'a', 'g', 0x00, 0x01, 0x00,
                    0x01, 0x00, 0x01, 0x00}),
          "Unconnected_Send: %s", hex(us).c_str());
    Request r;
    CHECK(decRequest(us.data(), us.size(), r) && r.service == SVC_UNCONN_SEND, "обёртка разобрана");
    Bytes back, route;
    CHECK(parseUnconnectedSend(r.data.data(), r.data.size(), back, route) && back == emb &&
          same(route, {0x01, 0x00}), "встроенный запрос и маршрут: %s / %s",
          hex(back).c_str(), hex(route).c_str());

    // Нечётный встроенный запрос дополняется нулём перед размером маршрута.
    Bytes odd = emb;
    odd.push_back(0x55);
    const Bytes us2 = unconnectedSend(odd, routeBackplane(1));
    CHECK(us2.size() == 6 + 2 + 2 + 11 + 1 + 2 + 2, "длина с дополнением: %u",
          unsigned(us2.size()));
    CHECK(decRequest(us2.data(), us2.size(), r) &&
          parseUnconnectedSend(r.data.data(), r.data.size(), back, route) && back == odd &&
          same(route, {0x01, 0x01}), "нечётный запрос разобран: %s", hex(back).c_str());

    const Bytes a = readTag(tag, 1);
    const Bytes bb = request(SVC_GET_ATTR, pathTo(CLASS_IDENTITY, 1, IDENT_SERIAL));
    const Bytes m = multipleData({a, bb});
    CHECK(m[0] == 2 && m[1] == 0, "счётчик 2");
    CHECK(m[2] == 6 && m[3] == 0, "первое смещение 2+2·2 = 6: %u", unsigned(m[2]));
    CHECK(m[4] == uint8_t(6 + a.size()) && m[5] == 0, "второе смещение");
    std::vector<Bytes> parts;
    CHECK(parseMultiple(m.data(), m.size(), parts) && parts.size() == 2 && parts[0] == a &&
          parts[1] == bb, "части разобраны: %u", unsigned(parts.size()));
    Bytes bad = m;
    bad[2] = 0x02;      // смещение внутрь таблицы смещений
    CHECK(!parseMultiple(bad.data(), bad.size(), parts), "неверное смещение отвергнуто");

    const std::vector<uint16_t> attrs = {1, 2, 7};
    const Bytes al = attrListData(attrs);
    CHECK(same(al, {0x03, 0x00, 0x01, 0x00, 0x02, 0x00, 0x07, 0x00}), "Get_Attribute_List: %s",
          hex(al).c_str());
    std::vector<uint16_t> got;
    CHECK(parseAttrListData(al.data(), al.size(), got) && got == attrs, "номера атрибутов обратно");
    std::vector<AttrResult> res(2);
    res[0].attr = 1;
    res[0].value = {0xF7, 0x04};
    res[1].attr = 9;
    res[1].status = ST_ATTR_NOT_SUPPORTED;
    const Bytes alr = attrListReply(res);
    CHECK(same(alr, {0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0xF7, 0x04, 0x09, 0x00, 0x14, 0x00}),
          "ответ на список атрибутов: %s", hex(alr).c_str());
}

// ----------------------------------------------------- Типы данных CIP ------
static void testTypes() {
    std::printf("Типы данных CIP\n");
    CHECK(typeSize(T_BOOL) == 1 && typeSize(T_INT) == 2 && typeSize(T_DINT) == 4 &&
          typeSize(T_LINT) == 8, "размеры целых");
    CHECK(typeSize(T_REAL) == 4 && typeSize(T_LREAL) == 8, "размеры с плавающей точкой");
    CHECK(typeSize(T_BYTE) == 1 && typeSize(T_WORD) == 2 && typeSize(T_DWORD) == 4 &&
          typeSize(T_LWORD) == 8, "BYTE/WORD/DWORD/LWORD — 0xD1…0xD4");
    CHECK(T_BYTE == 0xD1 && T_WORD == 0xD2 && T_DWORD == 0xD3, "коды по OpENer/libplctag/pycomm3");
    CHECK(typeSize(T_STRING) < 0 && typeSize(T_SHORT_STRING) < 0, "строки — переменной длины");
    CHECK(typeSigned(T_DINT) && !typeSigned(T_UDINT) && typeReal(T_REAL) && !typeReal(T_DINT),
          "знак и плавающая точка");
    CHECK(std::string(typeName(T_REAL)) == "REAL" && *typeName(0x55) == 0, "подписи типов");
    CHECK(typeText(0x55) == "тип 0x55", "неизвестный тип числом: %s", typeText(0x55).c_str());

    double v = 0;
    const uint8_t dint[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(decodeValue(T_DINT, dint, 4, v) && v == -1, "DINT FF FF FF FF = -1: %g", v);
    CHECK(decodeValue(T_UDINT, dint, 4, v) && v == 4294967295.0, "UDINT = 4294967295: %g", v);
    const uint8_t intv[2] = {0x2E, 0xFB};
    CHECK(decodeValue(T_INT, intv, 2, v) && v == -1234, "INT 2E FB = -1234: %g", v);
    const uint8_t real1[4] = {0x00, 0x00, 0x80, 0x3F};
    CHECK(decodeValue(T_REAL, real1, 4, v) && std::fabs(v - 1.0) < 1e-9, "REAL 1.0: %g", v);
    CHECK(!decodeValue(T_DINT, dint, 3, v), "мало октетов — отказ");
    CHECK(!decodeValue(T_STRING, dint, 4, v), "строка — не число");

    Bytes o;
    CHECK(encodeValue(T_REAL, 1.0, o) && same(o, {0x00, 0x00, 0x80, 0x3F}), "запись REAL 1.0: %s",
          hex(o).c_str());
    o.clear();
    CHECK(encodeValue(T_INT, -1234, o) && same(o, {0x2E, 0xFB}), "запись INT -1234: %s",
          hex(o).c_str());
    o.clear();
    CHECK(encodeValue(T_BOOL, 1, o) && same(o, {0xFF}), "BOOL истина — 0xFF");
    o.clear();
    encodeValue(T_USINT, 1000, o);
    CHECK(same(o, {0xFF}), "USINT ограничивается сверху: %s", hex(o).c_str());
    o.clear();
    encodeValue(T_SINT, -500, o);
    CHECK(same(o, {0x80}), "SINT ограничивается снизу: %s", hex(o).c_str());

    o.clear();
    encString(o, "AB");
    CHECK(same(o, {0x02, 0x00, 'A', 'B'}), "STRING — длина UINT: %s", hex(o).c_str());
    o.clear();
    encShortString(o, "AB");
    CHECK(same(o, {0x02, 'A', 'B'}), "SHORT_STRING — длина USINT: %s", hex(o).c_str());
    const uint8_t ss[4] = {0x02, 'A', 'B', 0};
    CHECK(valueText(T_SHORT_STRING, ss, 3) == "«AB»", "текст SHORT_STRING: %s",
          valueText(T_SHORT_STRING, ss, 3).c_str());
    CHECK(valueText(T_DINT, dint, 4) == "-1", "текст DINT");
    CHECK(valueText(T_UDINT, dint, 4) == "4294967295", "текст UDINT");
}

// ------------------------------------------------------------ Logix ---------
static void testLogix() {
    std::printf("Logix: чтение, запись, фрагменты, биты\n");
    Bytes tag;
    std::string why;
    pathTag("Counter", tag, why);
    CHECK(same(readTagFrag(tag, 4, 0x100),
               {0x52, 0x05, 0x91, 0x07, 'C', 'o', 'u', 'n', 't', 'e', 'r', 0x00,
                0x04, 0x00, 0x00, 0x01, 0x00, 0x00}),
          "Read Tag Fragmented: %s", hex(readTagFrag(tag, 4, 0x100)).c_str());

    Bytes val;
    encodeValue(T_DINT, 42, val);
    const Bytes w = writeTag(tag, T_DINT, 1, val);
    CHECK(same(w, {0x4D, 0x05, 0x91, 0x07, 'C', 'o', 'u', 'n', 't', 'e', 'r', 0x00,
                   0xC4, 0x00, 0x01, 0x00, 0x2A, 0x00, 0x00, 0x00}),
          "Write Tag DINT 42: %s", hex(w).c_str());

    const Bytes wf = writeTagFrag(tag, T_DINT, 2, 8, val);
    CHECK(wf[12] == 0xC4 && wf[13] == 0x00 && wf[14] == 0x02 && wf[15] == 0x00 &&
          wf[16] == 0x08 && wf[17] == 0 && wf[18] == 0 && wf[19] == 0,
          "Write Tag Fragmented: тип, элементы, 32-битное смещение: %s", hex(wf).c_str());

    // Ответ Read Tag: тип 2 октета, затем данные.
    const uint8_t rep[6] = {0xC4, 0x00, 0x2A, 0x00, 0x00, 0x00};
    CipValue tv;
    CHECK(parseTagValue(rep, 6, tv) && tv.type == T_DINT && tv.data.size() == 4, "тип в ответе");
    double v = 0;
    CHECK(decodeValue(tv.type, tv.data.data(), tv.data.size(), v) && v == 42, "значение 42: %g", v);
    // Структура: A0 02 + handle, затем тело.
    const uint8_t rep2[8] = {0xA0, 0x02, 0xCE, 0x0F, 0x01, 0x02, 0x03, 0x04};
    CHECK(parseTagValue(rep2, 8, tv) && tv.type == T_STRUCT && tv.handle == 0x0FCE &&
          tv.data.size() == 4, "структура: handle 0x%04X", unsigned(tv.handle));
    Bytes hdr;
    encTypeHeader(hdr, T_STRUCT, 0x0FCE);
    CHECK(same(hdr, {0xA0, 0x02, 0xCE, 0x0F}), "заголовок структуры: %s", hex(hdr).c_str());

    Bytes orM, andM;
    bitMasks(4, 5, true, orM, andM);
    CHECK(same(orM, {0x20, 0x00, 0x00, 0x00}) && same(andM, {0xFF, 0xFF, 0xFF, 0xFF}),
          "установка бита 5: %s / %s", hex(orM).c_str(), hex(andM).c_str());
    bitMasks(4, 5, false, orM, andM);
    CHECK(same(orM, {0x00, 0x00, 0x00, 0x00}) && same(andM, {0xDF, 0xFF, 0xFF, 0xFF}),
          "сброс бита 5: %s / %s", hex(orM).c_str(), hex(andM).c_str());
    bitMasks(2, 9, true, orM, andM);
    CHECK(same(orM, {0x00, 0x02}), "бит 9 во втором октете: %s", hex(orM).c_str());
    const Bytes rmw = readModifyWrite(tag, orM, andM);
    CHECK(rmw[0] == 0x4E && rmw[12] == 0x02 && rmw[13] == 0x00,
          "Read Modify Write: служба и размер маски: %s", hex(rmw).c_str());

    std::vector<SymbolEntry> syms;
    // Запись: UDINT номер, UINT длина имени, имя, UINT слово типа.
    const uint8_t list[] = {
        0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 'A', 'b', 'c', 0xC4, 0x00,
        0x05, 0x00, 0x00, 0x00, 0x02, 0x00, 'X', 'Y', 0xC1, 0x80,
    };
    CHECK(parseSymbolList(list, sizeof(list), syms) && syms.size() == 2, "список тегов разобран: %u",
          unsigned(syms.size()));
    if (syms.size() == 2) {
        CHECK(syms[0].instance == 1 && syms[0].name == "Abc" && syms[0].symbolType == 0x00C4,
              "первая запись: №%u «%s» 0x%04X", unsigned(syms[0].instance), syms[0].name.c_str(),
              unsigned(syms[0].symbolType));
        CHECK(syms[1].instance == 5 && syms[1].name == "XY" && syms[1].symbolType == 0x80C1,
              "вторая запись: №%u «%s» 0x%04X", unsigned(syms[1].instance), syms[1].name.c_str(),
              unsigned(syms[1].symbolType));
    }
    CHECK(!parseSymbolList(list, sizeof(list) - 1, syms), "обрезанная запись отвергнута");
    CHECK(!symbolIsStruct(0x00C4) && symbolIsStruct(0x8123), "бит 15 — структура");
    CHECK(symbolIsSystem(0x1000) && !symbolIsSystem(0x00C4), "бит 12 — служебный тег");
    CHECK(symbolDims(0x0000) == 0 && symbolDims(0x2000) == 1 && symbolDims(0x4000) == 2 &&
          symbolDims(0x6000) == 3, "биты 14-13 — размерности массива");
    CHECK(symbolTemplate(0x8ABC) == 0x0ABC, "биты 11-0 — шаблон структуры: 0x%04X",
          unsigned(symbolTemplate(0x8ABC)));
    CHECK(symbolAtomic(0x00C4) == T_DINT && symbolAtomic(0x02C1) == T_BOOL,
          "биты 7-0 — код простого типа");

    const Bytes gia = getInstanceAttrs(0, {2, 7, 8, 1});
    CHECK(same(gia, {0x55, 0x02, 0x20, 0x6B, 0x24, 0x00,
                     0x04, 0x00, 0x02, 0x00, 0x07, 0x00, 0x08, 0x00, 0x01, 0x00}),
          "Get_Instance_Attribute_List: %s", hex(gia).c_str());
}

// ----------------------------------------------------------- Монитор -------
static void testMonitor() {
    std::printf("Расшифровка пакетов для монитора\n");
    Bytes tag;
    std::string why;
    pathTag("Tag", tag, why);
    const Bytes cip = unconnectedSend(readTag(tag, 1), routeBackplane(0));
    const Bytes p = packet(CMD_SEND_RR_DATA, 0x11223344, sendRRData(cip));
    const std::string t = packetText(p.data(), p.size());
    CHECK(t.find("SendRRData") != std::string::npos, "команда: %s", t.c_str());
    CHECK(t.find("0x11223344") != std::string::npos, "сессия: %s", t.c_str());
    CHECK(t.find("Unconnected_Send") != std::string::npos, "служба: %s", t.c_str());
    CHECK(t.find("Read Tag") != std::string::npos, "встроенная служба: %s", t.c_str());
    CHECK(t.find("Tag") != std::string::npos, "имя тега: %s", t.c_str());

    Identity id;
    id.product = "MBVSim";
    id.serial = 7;
    id.vendor = 1271;
    const Bytes li = packet(CMD_LIST_IDENTITY, 0, listIdentityData(id), nullptr, ENCAP_OK);
    const std::string t2 = packetText(li.data(), li.size());
    CHECK(t2.find("ListIdentity") != std::string::npos && t2.find("MBVSim") != std::string::npos,
          "ListIdentity: %s", t2.c_str());

    const Bytes bad = packet(CMD_SEND_RR_DATA, 1, Bytes{}, nullptr, ENCAP_BAD_SESSION);
    const std::string t3 = packetText(bad.data(), bad.size());
    CHECK(t3.find("сессии") != std::string::npos, "статус инкапсуляции: %s", t3.c_str());
    CHECK(packetText(bad.data(), 10).find("короче") != std::string::npos, "короткий пакет");

    Bytes val;
    encodeValue(T_DINT, 42, val);
    Bytes repCip;
    Bytes body;
    body.push_back(0xC4);
    body.push_back(0x00);
    body.insert(body.end(), val.begin(), val.end());
    encResponse(repCip, SVC_READ_TAG, ST_OK, body);
    const Bytes rp = packet(CMD_SEND_RR_DATA, 1, sendRRData(repCip));
    const std::string t4 = packetText(rp.data(), rp.size());
    CHECK(t4.find("ответ Read Tag") != std::string::npos && t4.find("успех") != std::string::npos,
          "ответ: %s", t4.c_str());
}

// ----------------------------------------------------------- Модель -------
static void testModel() {
    std::printf("Модель точек: привязка, биты, сборки, проверки\n");
    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 10);
    d.defineBlock(TBL_COIL, 0, 16);

    EipPointTable t;
    std::vector<EipAssembly> asms;

    EipPoint a;
    a.kind = EIP_ATTR;
    a.name = "Уставка";
    a.cls = 0x64;
    a.instance = 1;
    a.attr = 3;
    a.type = T_REAL;
    a.writable = true;
    a.bind.enabled = true;
    a.bind.table = TBL_HOLDING;
    a.bind.format = FMT_FLOAT;
    a.bind.address = 0;
    CHECK(eipPointCheck(t, asms, a, -1).empty(), "точка-атрибут проходит проверку: %s",
          eipPointCheck(t, asms, a, -1).c_str());
    t.add(a);
    CHECK(!eipPointCheck(t, asms, a, -1).empty(), "второй раз то же имя — отказ");
    EipPoint dup = a;
    dup.name = "Другое";
    CHECK(!eipPointCheck(t, asms, dup, -1).empty(), "тот же класс/экз./атрибут — отказ");

    eipWriteValue(d, t.at(0), 12.5);
    bool ok = false;
    CHECK(eipRead(d, t.at(0), &ok) == 12.5 && ok, "значение через привязку: %g",
          eipRead(d, t.at(0)));
    Bytes enc;
    CHECK(eipEncodeValue(d, t.at(0), enc) && same(enc, {0x00, 0x00, 0x48, 0x41}),
          "REAL 12.5 в октетах: %s", hex(enc).c_str());
    const uint8_t newVal[4] = {0x00, 0x00, 0x20, 0x41};   // 10.0
    CHECK(eipStoreRaw(d, t.at(0), newVal, 4, 1000) && eipRead(d, t.at(0)) == 10.0,
          "пришло 10.0: %g", eipRead(d, t.at(0)));
    CHECK(t.at(0).haveValue && t.at(0).timeUs == 1000, "время и признак значения");
    CHECK(!eipStoreRaw(d, t.at(0), newVal, 3, 1000), "мало октетов — отказ");

    // Битовые точки одного адреса складываются в одно значение.
    EipPoint b;
    b.kind = EIP_ATTR;
    b.cls = 0x64;
    b.instance = 1;
    b.attr = 4;
    b.type = T_DWORD;
    b.writable = true;
    for (int i = 0; i < 3; ++i) {
        b.bit = i * 4;
        b.name = "Бит " + std::to_string(b.bit);
        b.bind.enabled = true;
        b.bind.table = TBL_COIL;
        b.bind.address = uint16_t(i);
        CHECK(eipPointCheck(t, asms, b, -1).empty(), "битовая точка проходит: %s",
              eipPointCheck(t, asms, b, -1).c_str());
        t.add(b);
    }
    b.bit = 32;
    b.name = "Бит 32";
    CHECK(!eipPointCheck(t, asms, b, -1).empty(), "бит 32 в DWORD — отказ");

    d.coil.set(0, true);
    d.coil.set(1, false);
    d.coil.set(2, true);
    enc.clear();
    CHECK(eipEncodeAttr(d, t, 0x64, 1, 4, enc) && enc.size() == 4, "атрибут собран: %s",
          hex(enc).c_str());
    CHECK(same(enc, {0x01, 0x01, 0x00, 0x00}), "биты 0 и 8 подняты, 4 — нет: %s", hex(enc).c_str());
    const uint8_t word[4] = {0x10, 0x00, 0x00, 0x00};     // только бит 4
    CHECK(eipDecodeAttr(d, t, 0x64, 1, 4, word, 4, 2000, true), "запись атрибута разложена по битам");
    CHECK(!d.coil.get(0) && d.coil.get(1) && !d.coil.get(2), "биты в катушках: %d%d%d",
          d.coil.get(0), d.coil.get(1), d.coil.get(2));

    // Сборка: смещения и размер.
    EipAssembly asmIn;
    asmIn.instance = 100;
    asmIn.size = 4;
    CHECK(eipAssemblyCheck(asms, asmIn, -1).empty(), "сборка проходит проверку");
    asms.push_back(asmIn);
    CHECK(!eipAssemblyCheck(asms, asmIn, -1).empty(), "тот же экземпляр — отказ");
    EipPoint ap;
    ap.kind = EIP_ASSEMBLY;
    ap.name = "Слово сборки";
    ap.asmInstance = 100;
    ap.asmOffset = 2;
    ap.type = T_INT;
    ap.value = -2;
    CHECK(eipPointCheck(t, asms, ap, -1).empty(), "точка сборки проходит: %s",
          eipPointCheck(t, asms, ap, -1).c_str());
    t.add(ap);
    EipPoint bad = ap;
    bad.name = "За краем";
    bad.asmOffset = 3;
    CHECK(!eipPointCheck(t, asms, bad, -1).empty(), "за край сборки — отказ");
    bad.asmInstance = 7;
    bad.asmOffset = 0;
    CHECK(!eipPointCheck(t, asms, bad, -1).empty(), "нет такой сборки — отказ");

    Bytes data;
    eipAssemblyData(d, t, asms[0], data);
    CHECK(same(data, {0x00, 0x00, 0xFE, 0xFF}), "данные сборки: %s", hex(data).c_str());
    const uint8_t fromMaster[4] = {0, 0, 0x0A, 0x00};
    CHECK(eipAssemblyStore(d, t, asms[0], fromMaster, 4, 3000), "сборка записана");
    CHECK(t.at(t.size() - 1).value == 10, "значение из сборки: %g", t.at(t.size() - 1).value);

    // Тег Logix: имя проверяется кодеком пути.
    EipPoint tg;
    tg.kind = EIP_TAG;
    tg.name = "Program:Main.Counter";
    tg.type = T_DINT;
    CHECK(eipPointCheck(t, asms, tg, -1).empty(), "имя тега годится: %s",
          eipPointCheck(t, asms, tg, -1).c_str());
    t.add(tg);
    tg.name = "Bad-Name";
    CHECK(!eipPointCheck(t, asms, tg, -1).empty(), "недопустимое имя тега — отказ");

    Bytes path;
    std::string why;
    CHECK(eipPointPath(t.at(0), path, why) && same(path, {0x20, 0x64, 0x24, 0x01, 0x30, 0x03}),
          "путь к атрибуту: %s", hex(path).c_str());
    CHECK(eipPointPath(t.at(4), path, why) &&
          same(path, {0x20, 0x04, 0x24, 0x64, 0x30, 0x03}),
          "путь к сборке 100: %s", hex(path).c_str());
    CHECK(eipPointPath(t.at(5), path, why) && path[0] == 0x91, "путь к тегу: %s",
          hex(path).c_str());

    // Поиск точки по разобранному пути — то, что делает адаптер.
    Path parsed;
    eipPointPath(t.at(0), path, why);
    CHECK(parsePath(path.data(), path.size(), parsed) && eipFindByPath(t, parsed) == 0,
          "атрибут найден по пути");
    eipPointPath(t.at(5), path, why);
    CHECK(parsePath(path.data(), path.size(), parsed) && eipFindByPath(t, parsed) == 5,
          "тег найден по пути");

    CHECK(eipPointAddrText(t.at(0)).find("класс 0x64") != std::string::npos, "подпись адреса: %s",
          eipPointAddrText(t.at(0)).c_str());
    CHECK(eipPointAddrText(t.at(1)).find("бит 0") != std::string::npos, "подпись бита: %s",
          eipPointAddrText(t.at(1)).c_str());
    CHECK(!eipFixedType(T_STRING) && eipFixedType(T_REAL), "строки точке не годятся");
}

static void testTemplates() {
    std::printf("Шаблоны точек\n");
    CHECK(eipTemplateNames().size() == 3, "шаблонов три: %u", unsigned(eipTemplateNames().size()));
    for (size_t i = 0; i < eipTemplateNames().size(); ++i) {
        EipPointTable t;
        std::vector<EipAssembly> asms;
        eipApplyTemplate(int(i), t, asms);
        CHECK(!t.empty(), "шаблон %u не пуст", unsigned(i));
        for (size_t k = 0; k < t.size(); ++k) {
            const std::string why = eipPointCheck(t, asms, t.at(k), int(k));
            CHECK(why.empty(), "шаблон %u, точка «%s»: %s", unsigned(i), t.at(k).name.c_str(),
                  why.c_str());
        }
    }
}

static void testProjectFile() {
    std::printf("EtherNet/IP в файле проекта\n");
    Project p;
    p.links.clear();
    p.addDefaultLink();
    LinkConfig& l = p.links.back();
    l.kind = LINK_TCP_SERVER;
    l.protocol = PROTO_EIP;
    l.net.port = TCP_PORT;
    l.eip.pollMs = 250;
    l.eip.packRequests = false;
    l.eip.useRoute = true;
    l.eip.broadcast = "192.168.1.255";
    p.addDefaultDevice(l.id);
    SlaveDevice* src = p.devices.back().get();
    src->eipnet.id.vendor = 1271;
    src->eipnet.id.serial = 0x00ABCDEF;
    src->eipnet.id.product = "Прибор";
    src->eipnet.host = "10.0.0.7";
    src->eipnet.useRoute = true;
    src->eipnet.slot = 2;
    eipApplyTemplate(0, src->eipPoints, src->eipAssemblies);
    src->eipPoints.at(0).bind.scale = 1.0;

    const std::string path = "тест_enip.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранено: %s", err.c_str());
    Project q;
    CHECK(loadProjectFile(q, path, err), "прочитано: %s", err.c_str());
    std::remove(path.c_str());
    if (q.links.empty() || q.devices.empty()) {
        CHECK(false, "в прочитанном проекте нет канала или устройства");
        return;
    }
    const LinkConfig& l2 = q.links.back();
    CHECK(l2.protocol == PROTO_EIP, "протокол канала EtherNet/IP");
    CHECK(l2.eip.pollMs == 250 && !l2.eip.packRequests && l2.eip.useRoute &&
          l2.eip.broadcast == "192.168.1.255", "настройки канала");
    const SlaveDevice* d = q.devices.back().get();
    CHECK(d->eipnet.id.vendor == 1271 && d->eipnet.id.serial == 0x00ABCDEF &&
          d->eipnet.id.product == "Прибор" && d->eipnet.host == "10.0.0.7" &&
          d->eipnet.useRoute && d->eipnet.slot == 2, "паспорт прибора");
    CHECK(d->eipAssemblies.size() == src->eipAssemblies.size(), "сборок столько же: %u",
          unsigned(d->eipAssemblies.size()));
    CHECK(d->eipPoints.size() == src->eipPoints.size(), "точек столько же: %u",
          unsigned(d->eipPoints.size()));
    bool equal = d->eipPoints.size() == src->eipPoints.size();
    for (size_t i = 0; equal && i < d->eipPoints.size(); ++i) {
        const EipPoint& x = d->eipPoints.at(i);
        const EipPoint& y = src->eipPoints.at(i);
        equal = x.kind == y.kind && x.name == y.name && x.cls == y.cls &&
                x.instance == y.instance && x.attr == y.attr &&
                x.asmInstance == y.asmInstance && x.asmOffset == y.asmOffset &&
                x.type == y.type && x.bit == y.bit && x.writable == y.writable &&
                x.bind.enabled == y.bind.enabled && x.bind.table == y.bind.table &&
                x.bind.address == y.bind.address;
    }
    CHECK(equal, "точки совпадают поле в поле");
}

int main() {
    std::printf("=== Тесты EtherNet/IP ===\n");
    testHeader();
    testCpf();
    testListIdentity();
    testPath();
    testMessageRouter();
    testUnconnectedSend();
    testTypes();
    testLogix();
    testMonitor();
    testModel();
    testTemplates();
    testProjectFile();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
