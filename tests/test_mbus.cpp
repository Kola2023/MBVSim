// Тесты M-Bus: кадры, заголовок, записи DIF/VIF, время, вторичный адрес,
// модель записей с привязкой к Modbus и сохранение в проекте.
//
// Контрольная телеграмма — пример ответа водосчётчика из документации M-Bus
// (m-bus.com, раздел 6): длина 1Fh и контрольная сумма 18h сходятся с
// содержимым, то есть пример выписан верно, а не по памяти.
#include "../src/core/datamodel.h"
#include "../src/core/mbusrecord.h"
#include "../src/config/project_io.h"
#include "../src/proto/iec/ft12.h"
#include "../src/proto/mbus/mbuscodec.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mb;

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

static bool approx(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

// Пример из документации: водосчётчик PAD, № 12345678.
static const uint8_t kExample[] = {
    0x68, 0x1F, 0x1F, 0x68, 0x08, 0x02, 0x72, 0x78, 0x56, 0x34, 0x12, 0x24, 0x40, 0x01,
    0x07, 0x55, 0x00, 0x00, 0x00, 0x03, 0x13, 0x15, 0x31, 0x00, 0xDA, 0x02, 0x3B, 0x13,
    0x01, 0x8B, 0x60, 0x04, 0x37, 0x18, 0x02, 0x18, 0x16};

// ---------------------------------------------------------------------------
static void testFrameExample() {
    std::printf("M-Bus: кадр примера из документации\n");
    iec::Ft12Assembler as;
    as.setAddressSize(1);
    as.push(kExample, sizeof(kExample));
    iec::Ft12Frame f;
    std::string note;
    CHECK(as.next(f, note), "кадр собран");
    CHECK(note.empty(), "без мусора: %s", note.c_str());
    CHECK(f.kind == iec::Ft12Frame::K_VARIABLE, "кадр переменной длины");
    CHECK(f.ctrl == mbus::C_RSP_UD, "C = 08h, RSP_UD");
    CHECK(f.address == 2, "адрес 2");
    CHECK(f.asduLen == 1 + 12 + 16, "CI + заголовок + записи = 29, а не %u", unsigned(f.asduLen));
    CHECK(f.asdu[0] == mbus::CI_RSP_VARIABLE, "CI 72h");

    mbus::Telegram t;
    std::string err;
    CHECK(mbus::parseResponse(f.asdu[0], f.asdu + 1, f.asduLen - 1, t, err), "разобран: %s",
          err.c_str());
    CHECK(t.header.id == 12345678, "номер 12345678, а не %u", unsigned(t.header.id));
    CHECK(mbus::manDecode(t.header.man) == "PAD", "изготовитель PAD");
    CHECK(t.header.version == 1 && t.header.medium == 7, "версия 1, вода");
    CHECK(t.header.access == 0x55 && t.header.status == 0, "доступ 55h, состояние 0");
    CHECK(t.records.size() == 3, "три записи");
    CHECK(!t.moreFollows, "продолжения нет");

    if (t.records.size() == 3) {
        const mbus::Record& a = t.records[0];
        CHECK(a.dataCode == mbus::DC_INT24 && a.vif == 0x13, "объём, целое 24 бита");
        CHECK(approx(a.number, 12565), "число 12565 л");
        CHECK(approx(mbus::recordValue(a), 12.565), "12.565 м³");
        CHECK(mbus::recordValueText(a) == "12.565", "показ «12.565», а не «%s»",
              mbus::recordValueText(a).c_str());

        const mbus::Record& b = t.records[1];
        CHECK(b.function == mbus::FN_MAX, "максимум");
        CHECK(b.storage == 5, "номер хранения 5 (бит DIF + DIFE), а не %u", unsigned(b.storage));
        CHECK(b.dataCode == mbus::DC_BCD4 && b.vif == 0x3B, "расход, BCD 4 цифры");
        CHECK(approx(b.number, 113), "113 л/ч");

        const mbus::Record& c = t.records[2];
        CHECK(c.tariff == 2 && c.subunit == 1 && c.storage == 0, "тариф 2, подъединица 1");
        CHECK(c.dataCode == mbus::DC_BCD6 && c.vif == 0x04, "энергия 10 Вт·ч, BCD 6");
        CHECK(approx(mbus::recordValue(c), 218.37, 1e-9), "218.37 кВт·ч");
    }
    CHECK(mbus::telegramText(t).find("12345678") != std::string::npos, "номер в расшифровке");
}

static void testManufacturer() {
    std::printf("M-Bus: код изготовителя\n");
    CHECK(mbus::manEncode("PAD") == 0x4024, "PAD = 4024h");
    CHECK(mbus::manEncode("KAM") == 0x2C2D, "KAM = 2C2Dh");
    CHECK(mbus::manDecode(0x2C2D) == "KAM", "и обратно");
    CHECK(mbus::manEncode("ab1") == 0, "не буквы отвергаются");
    CHECK(!mbus::manValid("ABCD") && !mbus::manValid("AB"), "только три буквы");
}

static void testBcd() {
    std::printf("M-Bus: BCD\n");
    uint8_t b[4];
    mbus::bcdEncode(12345678, b, 4);
    CHECK(b[0] == 0x78 && b[1] == 0x56 && b[2] == 0x34 && b[3] == 0x12, "младший октет первым");
    bool ok = false;
    CHECK(mbus::bcdDecode(b, 4, ok) == 12345678 && ok, "обратно");
    const uint8_t bad[2] = {0x1A, 0x00};
    mbus::bcdDecode(bad, 2, ok);
    CHECK(!ok, "не цифра замечена");

    std::vector<uint8_t> d = {0x25, 0xF0};   // BCD4 «-025»: старшая тетрада F — минус
    double raw = 0;
    CHECK(mbus::decodeNumber(mbus::DC_BCD4, d, raw) && approx(raw, -25), "отрицательное BCD читается");
    std::string err;
    CHECK(!mbus::encodeNumber(mbus::DC_BCD4, -25, d, err), "но не пишется");
    CHECK(!mbus::encodeNumber(mbus::DC_BCD4, 10000, d, err), "10000 в 4 цифры не влезает");
    CHECK(mbus::encodeNumber(mbus::DC_BCD4, 9999, d, err) && d[0] == 0x99 && d[1] == 0x99,
          "9999 влезает");
}

static void testIntegers() {
    std::printf("M-Bus: целые и float\n");
    std::vector<uint8_t> d;
    std::string err;
    double raw = 0;
    CHECK(mbus::encodeNumber(mbus::DC_INT24, -2, d, err) && d.size() == 3 &&
              d[0] == 0xFE && d[1] == 0xFF && d[2] == 0xFF, "−2 в 24 битах");
    CHECK(mbus::decodeNumber(mbus::DC_INT24, d, raw) && approx(raw, -2), "знак восстановлен");
    CHECK(!mbus::encodeNumber(mbus::DC_INT8, 128, d, err), "128 в int8 не влезает");
    CHECK(mbus::encodeNumber(mbus::DC_INT8, -128, d, err), "−128 влезает");
    CHECK(mbus::encodeNumber(mbus::DC_INT48, 140737488355327.0, d, err) && d.size() == 6,
          "48 бит");
    CHECK(mbus::decodeNumber(mbus::DC_INT48, d, raw) && approx(raw, 140737488355327.0),
          "48 бит обратно");
    CHECK(mbus::encodeNumber(mbus::DC_REAL32, 1.5, d, err) && d.size() == 4 &&
              d[3] == 0x3F && d[2] == 0xC0, "float младшим октетом вперёд");
    CHECK(mbus::decodeNumber(mbus::DC_REAL32, d, raw) && approx(raw, 1.5), "float обратно");
    CHECK(!mbus::encodeNumber(mbus::DC_NONE, 1, d, err), "«нет данных» числа не несёт");
}

static void testTime() {
    std::printf("M-Bus: типы F и G\n");
    mbus::DateTime t;
    t.year = 2026; t.month = 9; t.day = 23; t.hour = 14; t.minute = 5;
    uint8_t f[4], g[2];
    mbus::encodeTypeF(t, f);
    // 2026: yy = 26 = 0b0011010 → младшие 3 бита 010, старшие 4 — 0011.
    CHECK(f[0] == 5, "минуты в младших 6 битах");
    CHECK(f[1] == 14, "часы в младших 5 битах второго октета");
    CHECK(f[2] == uint8_t(23 | (2 << 5)), "день и младшие биты года");
    CHECK(f[3] == uint8_t(9 | (3 << 4)), "месяц и старшие биты года");
    mbus::DateTime back;
    CHECK(mbus::decodeTypeF(f, back), "тип F разобран");
    CHECK(back.year == 2026 && back.month == 9 && back.day == 23 && back.hour == 14 &&
              back.minute == 5, "и совпал");
    f[0] |= 0x80;
    mbus::decodeTypeF(f, back);
    CHECK(back.invalid, "бит IV");

    mbus::encodeTypeG(t, g);
    CHECK(g[0] == f[2] && g[1] == f[3], "тип G = два старших октета типа F");
    CHECK(mbus::decodeTypeG(g, back) && back.year == 2026 && back.day == 23, "тип G разобран");

    // Биты сотен лет: новый прибор ставит 1 для XXI века.
    uint8_t hy[4] = {0, uint8_t(1 << 5), uint8_t(1 | (2 << 5)), uint8_t(1 | (3 << 4))};
    mbus::decodeTypeF(hy, back);
    CHECK(back.year == 2026, "сотни лет учтены: %d", back.year);
}

static void testSelection() {
    std::printf("M-Bus: вторичный адрес\n");
    mbus::Selection s;
    CHECK(mbus::selectionFromMask("1234FFFF", s), "маска разобрана");
    CHECK(s.id[0] == 0xFF && s.id[1] == 0xFF && s.id[2] == 0x34 && s.id[3] == 0x12,
          "младший октет первым");
    CHECK(mbus::selectionMask(s) == "1234FFFF", "и обратно");
    const uint16_t pad = mbus::manEncode("PAD");
    CHECK(mbus::selectionMatches(s, 12345678, pad, 1, 7), "12345678 подходит под 1234FFFF");
    CHECK(!mbus::selectionMatches(s, 12355678, pad, 1, 7), "12355678 — нет");
    s.man = mbus::manEncode("KAM");
    CHECK(!mbus::selectionMatches(s, 12345678, pad, 1, 7), "чужой изготовитель");
    const mbus::Selection e = mbus::selectionExact(12345678, pad, 1, 7);
    uint8_t out[8];
    mbus::buildSelection(e, out);
    CHECK(out[0] == 0x78 && out[3] == 0x12 && out[4] == 0x24 && out[5] == 0x40 &&
              out[6] == 1 && out[7] == 7, "раскладка как в заголовке");
    mbus::Selection p;
    CHECK(mbus::parseSelection(out, 8, p) && mbus::selectionMatches(p, 12345678, pad, 1, 7),
          "разбор");
    CHECK(!mbus::selectionFromMask("12A4FFFF", s) && !mbus::selectionFromMask("123", s),
          "негодная маска");
}

static void testRecordRoundTrip() {
    std::printf("M-Bus: сборка и разбор записей\n");
    mbus::Record r;
    r.dataCode = mbus::DC_INT32;
    r.function = mbus::FN_MIN;
    r.storage  = 37;          // бит в DIF + две DIFE
    r.tariff   = 5;
    r.subunit  = 2;
    r.vif      = 0x06;
    std::string err;
    CHECK(mbus::encodeNumber(r.dataCode, 1234, r.data, err), "число");
    std::vector<uint8_t> w;
    CHECK(mbus::encodeRecord(r, w, err), "собрана: %s", err.c_str());
    CHECK(w[0] == uint8_t(0x04 | (2 << 4) | 0x40 | 0x80), "DIF: код, функция, бит архива, расширение");

    std::vector<mbus::Record> out;
    std::vector<uint8_t> mfr;
    bool more = false;
    CHECK(mbus::parseRecords(w.data(), w.size(), out, more, mfr, err) && out.size() == 1,
          "разобрана: %s", err.c_str());
    if (out.size() == 1) {
        CHECK(out[0].storage == 37 && out[0].tariff == 5 && out[0].subunit == 2,
              "архив %u, тариф %u, подъединица %u", unsigned(out[0].storage),
              unsigned(out[0].tariff), unsigned(out[0].subunit));
        CHECK(out[0].function == mbus::FN_MIN && approx(out[0].number, 1234), "функция и число");
        CHECK(mbus::sameKey(out[0], r), "ключ совпал");
    }

    // Продолжение и заполнитель
    const uint8_t tail[] = {0x2F, 0x01, 0xFD, 0x0B, 0x05, 0x1F, 0xAA, 0xBB};
    out.clear();
    CHECK(mbus::parseRecords(tail, sizeof(tail), out, more, mfr, err), "хвост разобран: %s",
          err.c_str());
    CHECK(out.size() == 1 && out[0].vif == mbus::VIF_EXT_FD && out[0].vife.size() == 1 &&
              out[0].vife[0] == 0x0B, "расширение FD сохранено как есть");
    CHECK(more && mfr.size() == 2, "1Fh: будет ещё, два октета изготовителя");

    // Обрыв
    const uint8_t cut[] = {0x04, 0x03, 0x01, 0x02};
    out.clear();
    CHECK(!mbus::parseRecords(cut, sizeof(cut), out, more, mfr, err), "обрыв данных замечен");

    // Строка
    mbus::Record s;
    s.dataCode = mbus::DC_VARIABLE;
    s.vif = mbus::VIF_FABRICATION;
    s.text = "ABC";
    w.clear();
    CHECK(mbus::encodeRecord(s, w, err) && w.size() == 2 + 1 + 3, "строка собрана");
    out.clear();
    CHECK(mbus::parseRecords(w.data(), w.size(), out, more, mfr, err) && out.size() == 1 &&
              out[0].text == "ABC" && out[0].kind == mbus::Record::V_TEXT, "и разобрана");
}

static void testVifTable() {
    std::printf("M-Bus: таблица VIF\n");
    mbus::VifInfo v = mbus::vifInfo(0x03);
    CHECK(v.kind == mbus::VK_NUMBER && std::string(v.unit) == "кВт·ч" && v.exp10 == -3,
          "03h: 1 Вт·ч = 0.001 кВт·ч");
    CHECK(mbus::vifResolution(0x03) == "0.001 кВт·ч", "шаг «%s»", mbus::vifResolution(0x03).c_str());
    CHECK(mbus::vifInfo(0x07).exp10 == 1, "07h: 10 кВт·ч");
    CHECK(mbus::vifInfo(0x13).exp10 == -3 && std::string(mbus::vifInfo(0x13).unit) == "м³",
          "13h: литр");
    CHECK(mbus::vifInfo(0x5A).exp10 == -1, "5Ah: 0.1 °C");
    CHECK(mbus::vifInfo(0x6B).exp10 == 0 && std::string(mbus::vifInfo(0x6B).unit) == "бар",
          "6Bh: 1 бар");
    CHECK(mbus::vifInfo(0x26).kind == mbus::VK_DURATION &&
              std::string(mbus::vifInfo(0x26).unit) == "ч", "26h: время работы в часах");
    CHECK(mbus::vifInfo(0x6D).kind == mbus::VK_DATETIME, "6Dh: дата и время");
    CHECK(mbus::vifInfo(0x78).kind == mbus::VK_PLAIN, "78h: заводской номер");
    CHECK(mbus::vifInfo(0xFD).kind == mbus::VK_UNKNOWN, "FDh: не угадываем");
    for (const auto& c : mbus::vifChoices())
        CHECK(mbus::vifInfo(c.vif).kind != mbus::VK_UNKNOWN, "выбор %02Xh известен", c.vif);
}

// ---------------------------------------------------------------------------
static void testModel() {
    std::printf("M-Bus: запись модели и привязка\n");
    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 10);
    d.regs(TBL_HOLDING).set(0, 12345);

    MbusRecord r;
    r.dataCode = mbus::DC_INT32;
    r.vif = 0x03;                 // шаг 1 Вт·ч
    r.bind.enabled = true;
    r.bind.table = TBL_HOLDING;
    r.bind.address = 0;
    r.bind.format = FMT_UNSIGNED;
    r.bind.scale = 0.1;           // регистр в десятых кВт·ч
    CHECK(mbusRecordCheck(r).empty(), "запись годна");

    mbus::Record w;
    std::string err;
    CHECK(mbusToWire(d, r, w, err), "на линию: %s", err.c_str());
    // 12345 × 0.1 = 1234.5 кВт·ч = 1234500 Вт·ч
    CHECK(approx(w.number, 1234500), "в линию 1234500, а не %.0f", w.number);
    CHECK(approx(mbus::recordValue(w), 1234.5, 1e-9), "показ 1234.5 кВт·ч");

    // Команда SND_UD пишет обратно в регистр — только если разрешено.
    CHECK(!mbusWriteValue(d, r, 1000.0, false, err), "только для чтения");
    r.acceptWrite = true;
    CHECK(mbusWriteValue(d, r, 1000.0, false, err), "разрешили — записано");
    CHECK(d.regs(TBL_HOLDING).get(0) == 10000, "в регистре 10000, а не %u",
          unsigned(d.regs(TBL_HOLDING).get(0)));

    // Шаг кВт·ч: 1234.5 уходит как 1235 (округление), а не обрезается.
    r.vif = 0x06;
    r.bind.enabled = false;
    r.value = 1234.5;
    CHECK(mbusToWire(d, r, w, err) && approx(w.number, 1235), "округлено до шага");

    // Дата: ноль — часы компьютера.
    MbusRecord t;
    t.vif = mbus::VIF_DATETIME;
    t.dataCode = mbus::DC_INT32;
    CHECK(mbusRecordCheck(t).empty(), "дата-время годна");
    CHECK(mbusToWire(d, t, w, err) && w.kind == mbus::Record::V_DATETIME && w.time.year >= 2026,
          "часы прибора — текущие");
    t.dataCode = mbus::DC_INT16;
    CHECK(!mbusRecordCheck(t).empty(), "дата-время в 16 битах отвергнута");

    MbusRecord bad;
    bad.dataCode = mbus::DC_NONE;
    CHECK(!mbusRecordCheck(bad).empty(), "«нет данных» отвергнуто");

    // Ключ: вторая запись с тем же ключом находится вторым вхождением.
    MbusRecordTable tab;
    MbusRecord a; a.vif = 0x13;
    tab.add(a); tab.add(a);
    mbus::Record k; k.vif = 0x13;
    CHECK(tab.findKey(k, 0) == 0 && tab.findKey(k, 1) == 1 && tab.findKey(k, 2) == -1,
          "повторяющиеся записи различаются по порядку");

    // Шаблоны собираются и все годны.
    for (size_t i = 0; i < mbusTemplateNames().size(); ++i) {
        MbusIdent id;
        MbusRecordTable recs;
        mbusApplyTemplate(int(i), id, recs);
        bool allOk = !recs.empty();
        for (const auto& x : recs.all()) {
            mbus::Record ww;
            if (!mbusRecordCheck(x).empty() || !mbusToWire(d, x, ww, err)) allOk = false;
        }
        CHECK(allOk, "шаблон «%s» годен", mbusTemplateNames()[i]);
    }
}

static void testProjectFile() {
    std::printf("M-Bus: сохранение в проекте\n");
    Project p;
    p.links.clear();
    p.addDefaultLink();
    LinkConfig& l = p.links[0];
    l.protocol = PROTO_MBUS;
    l.mbus.pollMs = 7000;
    l.mbus.initOnStart = false;
    p.addDefaultDevice(l.id);
    SlaveDevice* d = p.devices.back().get();
    d->unitId = 17;
    d->mbus.id = 87654321;
    d->mbus.man = "KAM";
    d->mbus.version = 3;
    d->mbus.medium = 0x07;
    d->mbus.status = 0x04;
    d->mbus.secondary = true;
    MbusRecord r;
    r.name = "Объём";
    r.vif = 0x13;
    r.dataCode = mbus::DC_BCD8;
    r.storage = 3;
    r.tariff = 1;
    r.function = mbus::FN_MAX;
    r.value = 42.5;
    r.acceptWrite = true;
    d->mbusRecords.add(r);
    MbusRecord b;
    b.vif = 0x5A;
    b.dataCode = mbus::DC_INT16;
    b.bind.enabled = true;
    b.bind.table = TBL_INPUT;
    b.bind.address = 5;
    b.bind.scale = 0.1;
    d->mbusRecords.add(b);
    MbusRecord x;
    x.vif = mbus::VIF_EXT_FD;
    x.vife = {0x0B};
    d->mbusRecords.add(x);

    const std::string path = "тест_mbus.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранён: %s", err.c_str());
    Project q;
    CHECK(loadProjectFile(q, path, err), "загружен: %s", err.c_str());
    std::remove(path.c_str());
    if (q.links.size() == 1 && q.devices.size() == 1) {
        CHECK(q.links[0].protocol == PROTO_MBUS, "протокол M-Bus");
        CHECK(q.links[0].mbus.pollMs == 7000 && !q.links[0].mbus.initOnStart, "параметры канала");
        const SlaveDevice& e = *q.devices[0];
        CHECK(e.unitId == 17 && e.mbus.id == 87654321 && e.mbus.man == "KAM" &&
                  e.mbus.version == 3 && e.mbus.medium == 7 && e.mbus.status == 4 &&
                  e.mbus.secondary, "вторичный адрес и заголовок");
        CHECK(e.mbusRecords.size() == 3, "три записи");
        if (e.mbusRecords.size() == 3) {
            const MbusRecord& a = e.mbusRecords.at(0);
            CHECK(a.name == "Объём" && a.vif == 0x13 && a.dataCode == mbus::DC_BCD8 &&
                      a.storage == 3 && a.tariff == 1 && a.function == mbus::FN_MAX &&
                      approx(a.value, 42.5) && a.acceptWrite, "первая запись целиком");
            const MbusRecord& c = e.mbusRecords.at(1);
            CHECK(c.bind.enabled && c.bind.table == TBL_INPUT && c.bind.address == 5 &&
                      approx(c.bind.scale, 0.1), "привязка");
            CHECK(e.mbusRecords.at(2).vife.size() == 1 && e.mbusRecords.at(2).vife[0] == 0x0B,
                  "VIFE сохранены");
        }
    } else {
        CHECK(false, "канал и устройство на месте");
    }
}

int main() {
    std::printf("=== Тесты M-Bus ===\n");
    testFrameExample();
    testManufacturer();
    testBcd();
    testIntegers();
    testTime();
    testSelection();
    testRecordRoundTrip();
    testVifTable();
    testModel();
    testProjectFile();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
