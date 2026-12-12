// Тесты прикладного уровня МЭК 60870-5: разбор и сборка ASDU, метки времени,
// точки и их привязка к таблицам Modbus.
//
// Проверяется то, что можно проверить без линии: кодек и модель. Транспорт
// (104 и 101) — отдельный слой и отдельные тесты.
//
// Контрольные кадры взяты не из головы: это байты, которые получаются по
// определению формата из стандарта, выписанные вручную и потом сверенные с
// разбором. Там, где кадр взят из живого обмена, это отмечено в комментарии.
#include "../src/core/datamodel.h"
#include "../src/core/iecpoint.h"
#include "../src/config/project_io.h"
#include "../src/proto/iec/apci.h"
#include "../src/proto/iec/ft12.h"
#include "../src/proto/iec/asdu.h"

#include <cstdarg>
#include <cmath>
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

static std::string hex(const uint8_t* p, int n) {
    std::string s;
    char b[8];
    for (int i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b), "%02X ", p[i]);
        s += b;
    }
    if (!s.empty()) s.pop_back();
    return s;
}

// ---------------------------------------------------------------------------
static void testTypes() {
    std::printf("МЭК: таблица типов\n");
    CHECK(iec::elementSize(iec::M_SP_NA_1) == 1, "одноэлементная — один байт");
    CHECK(iec::elementSize(iec::M_ME_NC_1) == 5, "float + качество — пять байт");
    CHECK(iec::elementSize(iec::M_ME_TF_1) == 12, "то же с меткой времени — двенадцать");
    CHECK(iec::elementSize(200) < 0, "неизвестный тип отвергается");
    CHECK(iec::typeHasTime(iec::M_SP_TB_1) && !iec::typeHasTime(iec::M_SP_NA_1),
          "метка времени только у типов с временем");
    CHECK(iec::typeIsCommand(iec::C_SC_NA_1) && !iec::typeIsCommand(iec::M_SP_NA_1),
          "команды отличаются от информации");

    // Сколько объектов влезет в один ASDU. У 104 длина APDU ограничена, и на
    // этом ограничении строится разбиение общего опроса на кадры.
    const iec::Params pr = iec::Params::forT104();
    const int nSeq = iec::objectsPerAsdu(iec::M_SP_NA_1, pr, true);
    const int nOne = iec::objectsPerAsdu(iec::M_SP_NA_1, pr, false);
    CHECK(nSeq > nOne, "последовательный вид вмещает больше: %d против %d", nSeq, nOne);
    CHECK(nSeq <= 127 && nOne <= 127, "больше 127 объектов в ASDU не бывает");
    CHECK(iec::objectsPerAsdu(iec::M_ME_TF_1, pr, false) >= 15,
          "измерений с меткой времени влезает не меньше пятнадцати: %d",
          iec::objectsPerAsdu(iec::M_ME_TF_1, pr, false));
}

static void testParseSingle() {
    std::printf("МЭК: разбор одноэлементной информации\n");

    // M_SP_NA_1, спорадически, станция 1, IOA 100 = вкл, достоверно.
    const uint8_t frame[] = {
        0x01,             // тип 1
        0x01,             // SQ=0, один объект
        0x03, 0x00,       // COT 3 (спорадически), источник 0
        0x01, 0x00,       // общий адрес 1
        0x64, 0x00, 0x00, // IOA 100
        0x01              // SIQ: SPI=1, качество чистое
    };
    iec::Asdu a;
    std::string err;
    CHECK(iec::parse(frame, sizeof(frame), iec::Params::forT104(), a, err),
          "разобрано: %s", err.c_str());
    CHECK(a.type == iec::M_SP_NA_1, "тип");
    CHECK(a.cause == iec::COT_SPONTANEOUS, "причина передачи");
    CHECK(!a.negative && !a.test, "биты P/N и T сняты");
    CHECK(a.commonAddress == 1, "общий адрес");
    CHECK(a.objects.size() == 1, "один объект");
    if (a.objects.size() == 1) {
        CHECK(a.objects[0].ioa == 100, "IOA = %u", unsigned(a.objects[0].ioa));
        CHECK(a.objects[0].value.kind == iec::Value::V_SINGLE, "вид значения");
        CHECK(a.objects[0].value.i == 1, "значение включено");
        CHECK(a.objects[0].quality == 0, "качество достоверное");
    }

    // Обратная сборка должна дать те же байты — это и есть проверка кодека.
    uint8_t out[64];
    const int n = iec::build(a, iec::Params::forT104(), out, sizeof(out), err);
    CHECK(n == int(sizeof(frame)) && std::memcmp(out, frame, sizeof(frame)) == 0,
          "сборка совпала с исходником: %s", hex(out, n > 0 ? n : 0).c_str());
}

static void testQualityBits() {
    std::printf("МЭК: биты качества\n");
    const uint8_t frame[] = {
        0x01, 0x01, 0x03, 0x00, 0x01, 0x00,
        0x0A, 0x00, 0x00,
        0x81                 // SPI=1 и IV
    };
    iec::Asdu a;
    std::string err;
    CHECK(iec::parse(frame, sizeof(frame), iec::Params::forT104(), a, err), "разобрано");
    CHECK(a.objects.size() == 1 && (a.objects[0].quality & iec::QB_IV),
          "бит IV распознан");
    CHECK(iec::qualityText(iec::QB_IV) == "недостоверно", "подпись качества");
    CHECK(iec::qualityText(0) == "достоверно", "чистое качество");

    // Перевод в качество тега: по этому качеству значение показывается в
    // таблице, и путать «недостоверно» с «замещено» нельзя.
    CHECK(!iec::toTagQuality(iec::QB_IV).good(), "IV — плохое качество");
    CHECK(iec::toTagQuality(iec::QB_SB).q == Q_UNCERTAIN &&
          iec::toTagQuality(iec::QB_SB).reason == QR_SUBSTITUTED,
          "SB — замещённое значение");
    CHECK(iec::toTagQuality(0).good(), "чистое качество — хорошее");
    CHECK(iec::toTagQuality(iec::QB_NT).reason == QR_DEVICE_FLAG,
          "NT помечено самим устройством");
}

static void testSequence() {
    std::printf("МЭК: последовательный вид (SQ=1)\n");

    // Три измерения подряд с IOA 1, 2, 3 — адрес передан один раз.
    iec::Asdu a;
    a.type = iec::M_ME_NB_1;
    a.sequence = true;
    a.cause = iec::COT_INTROGEN;
    a.commonAddress = 5;
    for (int i = 0; i < 3; ++i) {
        iec::Object o;
        o.ioa = uint32_t(1 + i);
        o.value.kind = iec::Value::V_SCALED;
        o.value.i = 100 * (i + 1);
        a.objects.push_back(o);
    }
    uint8_t buf[64];
    std::string err;
    const int n = iec::build(a, iec::Params::forT104(), buf, sizeof(buf), err);
    // 6 заголовка + 3 адреса + 3 объекта по 3 байта = 18
    CHECK(n == 18, "длина последовательного ASDU = %d: %s", n, hex(buf, n > 0 ? n : 0).c_str());
    CHECK(n > 1 && (buf[1] & 0x80) != 0 && (buf[1] & 0x7F) == 3, "VSQ: SQ=1, объектов 3");

    iec::Asdu b;
    CHECK(iec::parse(buf, size_t(n), iec::Params::forT104(), b, err), "разобрано: %s", err.c_str());
    CHECK(b.sequence && b.objects.size() == 3, "три объекта, последовательный вид");
    if (b.objects.size() == 3) {
        CHECK(b.objects[0].ioa == 1 && b.objects[1].ioa == 2 && b.objects[2].ioa == 3,
              "адреса восстановлены подряд: %u, %u, %u", unsigned(b.objects[0].ioa),
              unsigned(b.objects[1].ioa), unsigned(b.objects[2].ioa));
        CHECK(b.objects[2].value.i == 300, "значение третьего = %d", b.objects[2].value.i);
    }

    // Дырка в адресах в последовательном виде невозможна — и сборка обязана
    // отказать, а не молча соврать получателю.
    a.objects[2].ioa = 99;
    const int bad = iec::build(a, iec::Params::forT104(), buf, sizeof(buf), err);
    CHECK(bad < 0 && err.find("подряд") != std::string::npos,
          "несоседние адреса в SQ отвергнуты: «%s»", err.c_str());
}

static void testFloatAndTime() {
    std::printf("МЭК: float с меткой времени\n");

    iec::Asdu a;
    a.type = iec::M_ME_TF_1;
    a.cause = iec::COT_SPONTANEOUS;
    a.commonAddress = 1;
    iec::Object o;
    o.ioa = 4000;
    o.value.kind = iec::Value::V_FLOAT;
    o.value.f = 12.5f;
    o.quality = 0;
    o.time = iec::Time56::fromUnixMicros(1789000000ull * 1000000ull + 123000);
    a.objects.push_back(o);

    uint8_t buf[64];
    std::string err;
    const int n = iec::build(a, iec::Params::forT104(), buf, sizeof(buf), err);
    CHECK(n == 6 + 3 + 12, "длина = %d", n);

    iec::Asdu b;
    CHECK(iec::parse(buf, size_t(n), iec::Params::forT104(), b, err), "разобрано: %s", err.c_str());
    if (b.objects.size() == 1) {
        CHECK(b.objects[0].value.f == 12.5f, "значение float = %g", double(b.objects[0].value.f));
        CHECK(b.objects[0].time.valid, "метка времени на месте");
        // Метка идёт по кругу: секунды эпохи → CP56Time2a → секунды эпохи.
        const uint64_t back = b.objects[0].time.toUnixMicros();
        const uint64_t want = 1789000000ull * 1000000ull + 123000;
        CHECK(back == want, "время туда и обратно: %llu против %llu",
              (unsigned long long)back, (unsigned long long)want);
    }
}

static void testTime56() {
    std::printf("МЭК: метка времени CP56Time2a\n");

    // Байты выписаны по определению формата: 14 сентября 2026, 12:34:56.789.
    iec::Time56 t;
    t.ms = 56789; t.minute = 34; t.hour = 12; t.day = 14; t.month = 9; t.year = 26;
    t.valid = true;
    uint8_t b[7];
    t.encode(b);
    CHECK(b[0] == uint8_t(56789 & 0xFF) && b[1] == uint8_t(56789 >> 8),
          "миллисекунды младшим байтом вперёд: %s", hex(b, 7).c_str());
    CHECK(b[2] == 34 && b[3] == 12 && (b[4] & 0x1F) == 14 && (b[5] & 0x0F) == 9 && b[6] == 26,
          "поля на местах: %s", hex(b, 7).c_str());

    const iec::Time56 r = iec::Time56::decode(b);
    CHECK(r.ms == 56789 && r.minute == 34 && r.hour == 12 && r.day == 14 &&
          r.month == 9 && r.year == 26, "разбор вернул то же самое");
    CHECK(r.text().find("14.09.2026 12:34:56.789") != std::string::npos,
          "человеческий вид: «%s»", r.text().c_str());

    // Бит недостоверности метки не должен потеряться: по нему решают, можно ли
    // по этой метке восстанавливать порядок событий.
    t.invalid = true;
    t.encode(b);
    CHECK((b[2] & 0x80) != 0 && iec::Time56::decode(b).invalid, "бит IV метки жив");

    // Летнее время — отдельный бит, и его тоже нельзя проглотить.
    t.invalid = false; t.summer = true;
    t.encode(b);
    CHECK((b[3] & 0x80) != 0 && iec::Time56::decode(b).summer, "бит SU жив");
}

static void testCommands() {
    std::printf("МЭК: команды и уставки\n");

    // Однопозиционная команда «включить», исполнение (не выбор).
    const uint8_t sc[] = {
        0x2D,             // 45 = C_SC_NA_1
        0x01,
        0x06, 0x00,       // активация
        0x01, 0x00,
        0xE8, 0x03, 0x00, // IOA 1000
        0x01              // SCO: SCS=1, QU=0, S/E=0
    };
    iec::Asdu a;
    std::string err;
    CHECK(iec::parse(sc, sizeof(sc), iec::Params::forT104(), a, err), "команда разобрана");
    CHECK(a.type == iec::C_SC_NA_1 && a.cause == iec::COT_ACTIVATION, "тип и причина");
    if (a.objects.size() == 1) {
        CHECK(a.objects[0].ioa == 1000, "адрес команды");
        CHECK(a.objects[0].value.i == 1, "включить");
        CHECK(!a.objects[0].select, "это исполнение, а не выбор");
    }

    // Та же команда в режиме «выбор»: бит S/E поднят.
    uint8_t sel[sizeof(sc)];
    std::memcpy(sel, sc, sizeof(sc));
    sel[9] = 0x81;
    CHECK(iec::parse(sel, sizeof(sel), iec::Params::forT104(), a, err) &&
          a.objects.size() == 1 && a.objects[0].select,
          "бит выбора распознан");

    // Уставка с плавающей запятой.
    iec::Asdu se;
    se.type = iec::C_SE_NC_1;
    se.cause = iec::COT_ACTIVATION;
    se.commonAddress = 1;
    iec::Object o;
    o.ioa = 2000;
    o.value.kind = iec::Value::V_FLOAT;
    o.value.f = -3.25f;
    se.objects.push_back(o);
    uint8_t buf[32];
    const int n = iec::build(se, iec::Params::forT104(), buf, sizeof(buf), err);
    iec::Asdu back;
    CHECK(n > 0 && iec::parse(buf, size_t(n), iec::Params::forT104(), back, err),
          "уставка собрана и разобрана: %s", err.c_str());
    CHECK(back.objects.size() == 1 && back.objects[0].value.f == -3.25f,
          "уставка = %g", back.objects.empty() ? 0.0 : double(back.objects[0].value.f));

    // Общий опрос: квалификатор 20 — «опрос всех».
    const uint8_t ic[] = {0x64, 0x01, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x14};
    CHECK(iec::parse(ic, sizeof(ic), iec::Params::forT104(), a, err), "общий опрос разобран");
    CHECK(a.type == iec::C_IC_NA_1 && a.objects.size() == 1 && a.objects[0].qualifier == 20,
          "QOI = 20");
}

static void testBadFrames() {
    std::printf("МЭК: порченые кадры\n");
    iec::Asdu a;
    std::string err;
    const iec::Params pr = iec::Params::forT104();

    const uint8_t tooShort[] = {0x01, 0x01, 0x03};
    CHECK(!iec::parse(tooShort, sizeof(tooShort), pr, a, err), "обрывок отвергнут");
    CHECK(!err.empty(), "и причина названа: «%s»", err.c_str());

    const uint8_t unknown[] = {0xFE, 0x01, 0x03, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00};
    CHECK(!iec::parse(unknown, sizeof(unknown), pr, a, err), "неизвестный тип отвергнут");
    CHECK(err.find("не поддерживается") != std::string::npos, "сказано, что именно не так");

    // Объявлено два объекта, а байтов хватает на один.
    const uint8_t cut[] = {0x01, 0x02, 0x03, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01};
    CHECK(!iec::parse(cut, sizeof(cut), pr, a, err), "обрезанный кадр отвергнут");

    // Лишние байты — верный признак неверно заданных длин полей.
    const uint8_t extra[] = {0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01, 0xFF};
    CHECK(!iec::parse(extra, sizeof(extra), pr, a, err), "лишние байты замечены");
    CHECK(err.find("Лишних") != std::string::npos, "и названы: «%s»", err.c_str());
}

static void testParams101() {
    std::printf("МЭК: укороченные поля (как у 101)\n");

    // У 101 длины полей задаются проектом. Проверяем самый короткий вариант:
    // COT 1 байт, общий адрес 1 байт, IOA 1 байт.
    iec::Params pr{1, 1, 1};
    iec::Asdu a;
    a.type = iec::M_SP_NA_1;
    a.cause = iec::COT_SPONTANEOUS;
    a.commonAddress = 7;
    iec::Object o;
    o.ioa = 9;
    o.value.kind = iec::Value::V_SINGLE;
    o.value.i = 1;
    a.objects.push_back(o);

    uint8_t buf[32];
    std::string err;
    const int n = iec::build(a, pr, buf, sizeof(buf), err);
    CHECK(n == 2 + 1 + 1 + 1 + 1, "длина короткого ASDU = %d: %s", n, hex(buf, n > 0 ? n : 0).c_str());

    iec::Asdu b;
    CHECK(iec::parse(buf, size_t(n), pr, b, err), "разобрано: %s", err.c_str());
    CHECK(b.commonAddress == 7 && b.objects.size() == 1 && b.objects[0].ioa == 9,
          "адреса на месте при коротких полях");

    // Тот же кадр, разобранный с длинами 104, обязан не совпасть — и это
    // ровно та ошибка, которую ловит проверка лишних байт.
    iec::Asdu c;
    CHECK(!iec::parse(buf, size_t(n), iec::Params::forT104(), c, err),
          "кадр 101 не прикидывается кадром 104");
}

// ---------------------------------------------------------------------------
static void testPoints() {
    std::printf("МЭК: список точек\n");
    IecPointTable t;
    IecPoint p;
    p.ioa = 100; p.type = iec::M_SP_NA_1;
    t.set(p);
    p.ioa = 50;
    t.set(p);
    p.ioa = 200;
    t.set(p);
    CHECK(t.size() == 3, "три точки");
    CHECK(t.at(0).ioa == 50 && t.at(1).ioa == 100 && t.at(2).ioa == 200,
          "список отсортирован по адресу");
    CHECK(t.find(100) != nullptr, "поиск находит");
    CHECK(t.find(101) == nullptr, "лишнего не находит");

    p.ioa = 100; p.name = "Второй раз";
    t.set(p);
    CHECK(t.size() == 3 && t.find(100)->name == "Второй раз",
          "повторная запись заменяет, а не добавляет");
    CHECK(t.remove(100) && t.size() == 2, "удаление");
    CHECK(!t.remove(100), "повторное удаление не находит");
}

static void testBinding() {
    std::printf("МЭК: привязка точки к таблице Modbus\n");

    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 16);
    d.defineBlock(TBL_COIL, 0, 16);
    d.holding.set(10, 1234);
    d.coil.set(3, true);
    d.noteLocalWrite(TBL_HOLDING, 10, 1);
    d.noteLocalWrite(TBL_COIL, 3, 1);

    // Измерение из регистра: значение идёт через множитель.
    IecPoint m;
    m.ioa = 1000;
    m.type = iec::M_ME_NC_1;
    m.bind.enabled = true;
    m.bind.table = TBL_HOLDING;
    m.bind.address = 10;
    m.bind.format = FMT_UNSIGNED;
    m.bind.scale = 0.1;

    uint8_t q = 0xFF;
    uint64_t ts = 0;
    iec::Value v = iecReadValue(d, m, q, ts);
    CHECK(v.kind == iec::Value::V_FLOAT && std::fabs(double(v.f) - 123.4) < 0.001,
          "регистр 1234 с множителем 0.1 дал %g", double(v.f));
    CHECK(q == 0, "качество достоверное: %u", unsigned(q));
    CHECK(ts != 0, "время значения взято из отметок устройства");

    // Бит из таблицы битов.
    IecPoint s;
    s.ioa = 1;
    s.type = iec::M_SP_NA_1;
    s.bind.enabled = true;
    s.bind.table = TBL_COIL;
    s.bind.address = 3;
    v = iecReadValue(d, s, q, ts);
    CHECK(v.kind == iec::Value::V_SINGLE && v.i == 1, "бит прочитан как одноэлементная");

    // Непривязанная точка хранит значение сама.
    IecPoint own;
    own.ioa = 7;
    own.type = iec::M_ME_NB_1;
    own.value.kind = iec::Value::V_SCALED;
    own.value.i = 77;
    own.quality = 0;
    v = iecReadValue(d, own, q, ts);
    CHECK(v.i == 77 && q == 0, "своё значение отдаётся как есть");

    // Неопределённый адрес: значение в таблице есть, но правды о нём нет —
    // качество обязано об этом сказать.
    IecPoint undef = m;
    undef.bind.address = 15;     // адрес объявлен блоком, но записи не было
    undef.bind.address = 900;    // а этот вообще вне блока
    v = iecReadValue(d, undef, q, ts);
    CHECK((q & iec::QB_NT) != 0, "необъявленный адрес помечен как неактуальный");
}

static void testCommandWrite() {
    std::printf("МЭК: команда пишет в привязанную таблицу\n");

    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 16);
    d.defineBlock(TBL_COIL, 0, 16);

    IecPoint p;
    p.ioa = 2000;
    p.type = iec::C_SE_NC_1;
    p.acceptCommands = true;
    p.bind.enabled = true;
    p.bind.table = TBL_HOLDING;
    p.bind.address = 4;
    p.bind.format = FMT_UNSIGNED;
    p.bind.scale = 0.1;

    iec::Value v;
    v.kind = iec::Value::V_FLOAT;
    v.f = 50.0f;
    std::string err;
    CHECK(iecWriteValue(d, p, v, err), "уставка записана: %s", err.c_str());
    CHECK(d.holding.get(4) == 500, "в регистре обратный пересчёт: %u", d.holding.get(4));
    CHECK(d.writeMarks.find(TBL_HOLDING, 4) != nullptr,
          "запись отмечена так же, как запись мастера Modbus");

    // Точка только для чтения команду не принимает, и об этом говорится.
    IecPoint ro = p;
    ro.acceptCommands = false;
    CHECK(!iecWriteValue(d, ro, v, err) && !err.empty(),
          "точка только для чтения отказала: «%s»", err.c_str());

    // Однопозиционная команда на бит.
    IecPoint c;
    c.ioa = 1;
    c.type = iec::C_SC_NA_1;
    c.acceptCommands = true;
    c.bind.enabled = true;
    c.bind.table = TBL_COIL;
    c.bind.address = 2;
    iec::Value on;
    on.kind = iec::Value::V_SINGLE;
    on.i = 1;
    CHECK(iecWriteValue(d, c, on, err), "команда на бит: %s", err.c_str());
    CHECK(d.coil.get(2), "бит включён");

    // Двухэлементная информация — это два соседних бита; проверяем оба
    // направления, потому что перепутать «включено» и «отключено» здесь легко.
    IecPoint dp;
    dp.ioa = 3;
    dp.type = iec::C_DC_NA_1;
    dp.acceptCommands = true;
    dp.bind.enabled = true;
    dp.bind.table = TBL_COIL;
    dp.bind.address = 8;
    iec::Value dv;
    dv.kind = iec::Value::V_DOUBLE;
    dv.i = 2;                       // вкл
    CHECK(iecWriteValue(d, dp, dv, err), "двухпозиционная команда");
    CHECK(d.coil.get(8) && !d.coil.get(9), "вкл: первый бит поднят, второй снят");

    IecPoint rd = dp;
    rd.type = iec::M_DP_NA_1;
    uint8_t q = 0; uint64_t ts = 0;
    const iec::Value back = iecReadValue(d, rd, q, ts);
    CHECK(back.kind == iec::Value::V_DOUBLE && back.i == 2,
          "чтение вернуло то же состояние: %d", back.i);
}

static void testProjectFile() {
    std::printf("МЭК: точки в файле проекта\n");

    Project p;
    p.links.clear();
    p.addDefaultLink();
    p.addDefaultDevice(p.links[0].id);
    SlaveDevice* d = p.devices.back().get();
    d->iecCommonAddress = 33;

    IecPoint a;
    a.ioa = 1001;
    a.type = iec::M_ME_NC_1;
    a.name = "Ток фазы A";
    a.group = 2;
    a.bind.enabled = true;
    a.bind.table = TBL_INPUT;
    a.bind.address = 12;
    a.bind.format = FMT_FLOAT;
    a.bind.scale = 2.0;
    a.bind.offset = -1.5;
    d->iecPoints.set(a);

    IecPoint b;
    b.ioa = 5;
    b.type = iec::M_SP_NA_1;
    b.name = "Реле";
    b.acceptCommands = true;
    b.value.kind = iec::Value::V_SINGLE;
    b.value.i = 1;
    b.quality = iec::QB_SB;
    d->iecPoints.set(b);

    const std::string path = "тест_мэк.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "проект сохранён: %s", err.c_str());

    Project q;
    CHECK(loadProjectFile(q, path, err), "проект загружен: %s", err.c_str());
    CHECK(q.devices.size() == 1, "устройство прочитано");
    if (q.devices.size() == 1) {
        const SlaveDevice& g = *q.devices[0];
        CHECK(g.iecCommonAddress == 33, "общий адрес = %u", unsigned(g.iecCommonAddress));
        CHECK(g.iecPoints.size() == 2, "две точки");
        const IecPoint* pa = g.iecPoints.find(1001);
        CHECK(pa != nullptr, "точка с привязкой найдена");
        if (pa) {
            CHECK(pa->name == "Ток фазы A", "подпись: «%s»", pa->name.c_str());
            CHECK(pa->type == iec::M_ME_NC_1 && pa->group == 2, "тип и группа");
            CHECK(pa->bind.enabled && pa->bind.table == TBL_INPUT && pa->bind.address == 12,
                  "привязка");
            CHECK(pa->bind.scale == 2.0 && pa->bind.offset == -1.5, "множитель и смещение");
        }
        const IecPoint* pb = g.iecPoints.find(5);
        CHECK(pb != nullptr && pb->acceptCommands, "точка без привязки найдена");
        if (pb) {
            CHECK(pb->value.kind == iec::Value::V_SINGLE && pb->value.i == 1,
                  "своё значение сохранилось");
            CHECK(pb->quality == iec::QB_SB, "качество сохранилось");
        }
    }
    std::remove(path.c_str());

    // Файл без точек МЭК — обычный модбасовский проект — не должен от этого
    // измениться ни на байт и обязан открываться как прежде.
    Project plain;
    plain.links.clear();
    plain.addDefaultLink();
    plain.addDefaultDevice(plain.links[0].id);
    const std::string path2 = "тест_мэк_без_точек.mbv";
    CHECK(saveProjectFile(plain, path2, err), "проект без МЭК сохранён");
    Project plain2;
    CHECK(loadProjectFile(plain2, path2, err), "и открывается");
    CHECK(plain2.devices.size() == 1 && plain2.devices[0]->iecPoints.empty(),
          "точек нет, как и было");
    std::remove(path2.c_str());
}

static void testDescribe() {
    std::printf("МЭК: расшифровка для монитора\n");
    iec::Asdu a;
    a.type = iec::M_SP_TB_1;
    a.cause = iec::COT_SPONTANEOUS;
    a.commonAddress = 1;
    iec::Object o;
    o.ioa = 100;
    o.value.kind = iec::Value::V_SINGLE;
    o.value.i = 1;
    o.quality = iec::QB_IV;
    o.time = iec::Time56::fromUnixMicros(1789000000ull * 1000000ull);
    a.objects.push_back(o);

    const std::string s = iec::describe(a);
    CHECK(s.find("M_SP_TB_1") != std::string::npos, "тип назван: «%s»", s.c_str());
    CHECK(s.find("спорадически") != std::string::npos, "причина названа");
    CHECK(s.find("IOA 100") != std::string::npos, "адрес показан");
    CHECK(s.find("вкл") != std::string::npos, "значение словами");
    CHECK(s.find("недостоверно") != std::string::npos, "качество словами");
}

// ------------------------------------------------------------ Транспорт ----
static void testApciBuild() {
    std::printf("МЭК 104: сборка кадров APCI\n");
    uint8_t b[32];

    // U-кадр STARTDT act — шесть байт, два младших бита признак U.
    int n = iec::buildU(iec::U_STARTDT_ACT, b, sizeof(b));
    CHECK(n == 6, "длина U-кадра = %d", n);
    CHECK(b[0] == 0x68 && b[1] == 4 && b[2] == 0x07 && b[3] == 0 && b[4] == 0 && b[5] == 0,
          "STARTDT act: %s", hex(b, 6).c_str());

    n = iec::buildU(iec::U_TESTFR_CON, b, sizeof(b));
    CHECK(b[2] == 0x83, "TESTFR con: %s", hex(b, 6).c_str());

    // S-кадр с N(R)=3: счётчик сдвинут на бит влево.
    n = iec::buildS(3, b, sizeof(b));
    CHECK(n == 6 && b[2] == 0x01 && b[4] == 0x06 && b[5] == 0x00,
          "S N(R)=3: %s", hex(b, 6).c_str());

    // I-кадр: счётчики и тело.
    const uint8_t asdu[] = {0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x64, 0x00, 0x00, 0x01};
    n = iec::buildI(1, 2, asdu, sizeof(asdu), b, sizeof(b));
    CHECK(n == 6 + int(sizeof(asdu)), "длина I-кадра = %d", n);
    CHECK(b[1] == 4 + sizeof(asdu), "поле длины считает управление и ASDU: %u", unsigned(b[1]));
    CHECK((b[2] & 0x01) == 0, "младший бит I-кадра нулевой");
    CHECK(b[2] == 0x02 && b[4] == 0x04, "N(S)=1, N(R)=2: %s", hex(b, 6).c_str());

    // Кадр, который не влезает, собрать нельзя — молча обрезать нечего.
    CHECK(iec::buildI(0, 0, asdu, sizeof(asdu), b, 8) < 0, "тесный буфер отвергнут");
}

static void testApciAssembler() {
    std::printf("МЭК 104: сборка кадров из потока\n");

    uint8_t frame[32];
    const uint8_t asdu[] = {0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x64, 0x00, 0x00, 0x01};
    const int fl = iec::buildI(7, 9, asdu, sizeof(asdu), frame, sizeof(frame));

    // Кадр пришёл двумя кусками — обычное дело для TCP.
    iec::ApduAssembler as;
    iec::Apdu ap;
    bool broken = false;
    as.push(frame, 4);
    CHECK(!as.next(ap, broken) && !broken, "половина кадра — ещё не кадр");
    as.push(frame + 4, size_t(fl) - 4);
    CHECK(as.next(ap, broken), "дособранный кадр разобран");
    CHECK(ap.format == iec::AP_I && ap.sendSeq == 7 && ap.recvSeq == 9,
          "счётчики: N(S)=%u N(R)=%u", unsigned(ap.sendSeq), unsigned(ap.recvSeq));
    CHECK(ap.asduLen == sizeof(asdu) && std::memcmp(ap.asdu, asdu, sizeof(asdu)) == 0,
          "тело кадра на месте");
    CHECK(!as.next(ap, broken), "второго кадра нет");

    // Два кадра одним куском.
    uint8_t two[64];
    uint8_t u[8];
    const int ul = iec::buildU(iec::U_TESTFR_ACT, u, sizeof(u));
    std::memcpy(two, frame, size_t(fl));
    std::memcpy(two + fl, u, size_t(ul));
    as.reset();
    as.push(two, size_t(fl + ul));
    CHECK(as.next(ap, broken) && ap.format == iec::AP_I, "первый из двух");
    CHECK(as.next(ap, broken) && ap.format == iec::AP_U && ap.ufunc == iec::U_TESTFR_ACT,
          "второй из двух");
    CHECK(!as.next(ap, broken), "и больше ничего");

    // Мусор вместо признака начала: синхронизацию восстанавливать нечем.
    as.reset();
    const uint8_t junk[] = {0x00, 0x04, 0x07, 0x00, 0x00, 0x00};
    as.push(junk, sizeof(junk));
    CHECK(!as.next(ap, broken) && broken, "мусор в потоке замечен");

    // Длина вне допустимого — тоже разрыв, а не «подождём ещё».
    as.reset();
    const uint8_t badLen[] = {0x68, 0x02, 0x00, 0x00, 0x00, 0x00};
    as.push(badLen, sizeof(badLen));
    CHECK(!as.next(ap, broken) && broken, "слишком короткое поле длины замечено");

    // Счётчик пятнадцатибитный: 32767 + 1 = 0. Проверяем кодек на границе.
    uint8_t big[32];
    iec::buildI(32767, 32767, asdu, sizeof(asdu), big, sizeof(big));
    as.reset();
    as.push(big, 6 + sizeof(asdu));
    CHECK(as.next(ap, broken) && ap.sendSeq == 32767 && ap.recvSeq == 32767,
          "наибольшие счётчики: %u/%u", unsigned(ap.sendSeq), unsigned(ap.recvSeq));
}

static void testT104Params() {
    std::printf("МЭК 104: проверка параметров\n");
    iec::T104Params p;
    CHECK(p.check().empty(), "значения по умолчанию согласованы: «%s»", p.check().c_str());

    p.w = 20; p.k = 12;
    CHECK(!p.check().empty(), "w больше k отвергнуто");
    p = iec::T104Params{};
    p.t2 = 20; p.t1 = 15;
    CHECK(!p.check().empty(), "t2 не меньше t1 отвергнуто: «%s»", p.check().c_str());
}

// ----------------------------------------------------------- FT1.2 (101) ----
static void testFt12Build() {
    std::printf("МЭК 101: сборка кадров FT1.2\n");
    uint8_t b[64];

    // Кадр постоянной длины: сброс канала, адрес 1.
    // 10 | C=0x40 (PRM=1, функция 0) | A=01 | CS=0x41 | 16
    int n = iec::ft12BuildFixed(iec::ft12CtrlPrimary(iec::PF_RESET_LINK, false, false),
                                1, 1, b, sizeof(b));
    CHECK(n == 5, "длина кадра постоянной длины = %d", n);
    CHECK(b[0] == 0x10 && b[1] == 0x40 && b[2] == 0x01 && b[3] == 0x41 && b[4] == 0x16,
          "байты: %s", hex(b, 5).c_str());

    // Запрос класса 2 с FCB=1: C = PRM|FCB|FCV|11 = 0x40|0x20|0x10|0x0B = 0x7B.
    n = iec::ft12BuildFixed(iec::ft12CtrlPrimary(iec::PF_REQ_CLASS2, true, true),
                            1, 1, b, sizeof(b));
    CHECK(b[1] == 0x7B, "управляющее поле запроса класса 2: %02X", unsigned(b[1]));
    CHECK(b[3] == uint8_t(0x7B + 1), "контрольная сумма — арифметическая: %02X", unsigned(b[3]));

    // Ответ вторичной с признаком «есть класс 1»: ACD = 0x20, функция 9.
    n = iec::ft12BuildFixed(iec::ft12CtrlSecondary(iec::SF_NO_DATA, true, false),
                            1, 1, b, sizeof(b));
    CHECK(b[1] == 0x29, "ACD в ответе вторичной: %02X", unsigned(b[1]));

    // Кадр переменной длины: 68 L L 68 C A ASDU CS 16, L = C + A + ASDU.
    const uint8_t asdu[] = {0x01, 0x01, 0x03, 0x00, 0x01, 0x00, 0x64, 0x00, 0x00, 0x01};
    n = iec::ft12BuildVariable(iec::ft12CtrlSecondary(iec::SF_USER_DATA, false, false),
                               7, 1, asdu, sizeof(asdu), b, sizeof(b));
    // 68 L L 68 (4) + C (1) + A (1) + ASDU + CS (1) + 16 (1) = ASDU + 8.
    CHECK(n == int(sizeof(asdu)) + 8, "длина кадра переменной длины = %d", n);
    CHECK(b[0] == 0x68 && b[3] == 0x68 && b[1] == b[2], "признаки начала и две длины");
    CHECK(b[1] == 1 + 1 + sizeof(asdu), "длина считает управление, адрес и ASDU: %u",
          unsigned(b[1]));
    {
        unsigned sum = 0;
        for (int i = 0; i < b[1]; ++i) sum += b[4 + i];
        CHECK(b[4 + b[1]] == uint8_t(sum & 0xFF), "контрольная сумма сошлась");
        CHECK(b[5 + b[1]] == 0x16, "конец кадра");
    }

    // Двухоктетный адрес — младший байт первым.
    n = iec::ft12BuildFixed(0x40, 0x0102, 2, b, sizeof(b));
    CHECK(n == 6 && b[2] == 0x02 && b[3] == 0x01, "адрес в два октета: %s", hex(b, 6).c_str());

    // ASDU, не влезающий в кадр, собрать нельзя.
    uint8_t big[250];
    std::memset(big, 0, sizeof(big));
    CHECK(iec::ft12BuildVariable(0x08, 1, 1, big, sizeof(big), b, sizeof(b)) < 0,
          "слишком длинный ASDU отвергнут");
}

static void testFt12Parse() {
    std::printf("МЭК 101: разбор кадров FT1.2\n");
    iec::Ft12Assembler as;
    as.setAddressSize(1);
    iec::Ft12Frame f;
    std::string note;

    // Одиночный символ — подтверждение.
    const uint8_t e5 = 0xE5;
    as.push(&e5, 1);
    CHECK(as.next(f, note) && f.kind == iec::Ft12Frame::K_SINGLE, "E5 распознан");

    // Кадр постоянной длины двумя кусками.
    uint8_t fx[8];
    const int fn = iec::ft12BuildFixed(iec::ft12CtrlPrimary(iec::PF_REQ_CLASS1, true, true),
                                       3, 1, fx, sizeof(fx));
    as.push(fx, 2);
    CHECK(!as.next(f, note), "половина кадра — ещё не кадр");
    as.push(fx + 2, size_t(fn) - 2);
    CHECK(as.next(f, note), "дособранный кадр разобран");
    CHECK(f.kind == iec::Ft12Frame::K_FIXED && f.prm && f.func == iec::PF_REQ_CLASS1,
          "первичная, запрос класса 1");
    CHECK(f.fcb && f.fcv, "биты FCB и FCV подняты");
    CHECK(f.address == 3, "адрес канала = %u", unsigned(f.address));

    // Кадр переменной длины с ASDU.
    const uint8_t asdu[] = {0x09, 0x01, 0x14, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x34, 0x12, 0x00};
    uint8_t vf[64];
    const int vn = iec::ft12BuildVariable(iec::ft12CtrlSecondary(iec::SF_USER_DATA, true, false),
                                          3, 1, asdu, sizeof(asdu), vf, sizeof(vf));
    as.push(vf, size_t(vn));
    CHECK(as.next(f, note), "кадр переменной длины разобран");
    CHECK(f.kind == iec::Ft12Frame::K_VARIABLE && !f.prm && f.func == iec::SF_USER_DATA,
          "вторичная, данные");
    CHECK(f.acd, "признак «есть класс 1» распознан");
    CHECK(f.asduLen == sizeof(asdu) && std::memcmp(f.asdu, asdu, sizeof(asdu)) == 0,
          "ASDU на месте, %u байт", unsigned(f.asduLen));

    // Мусор перед кадром линию не рвёт — он пропускается, о чём сказано.
    as.reset();
    const uint8_t junk[] = {0x00, 0xFF, 0x7E};
    as.push(junk, sizeof(junk));
    as.push(fx, size_t(fn));
    CHECK(as.next(f, note), "кадр после мусора найден");
    CHECK(note.find("Пропущено") != std::string::npos, "о мусоре сказано: «%s»", note.c_str());

    // Испорченная контрольная сумма: кадр отвергнут, поиск продолжается.
    as.reset();
    uint8_t bad[8];
    std::memcpy(bad, fx, size_t(fn));
    bad[3] = uint8_t(bad[3] + 1);
    as.push(bad, size_t(fn));
    as.push(fx, size_t(fn));
    bool found = false;
    for (int i = 0; i < 8 && !found; ++i) {
        if (as.next(f, note)) found = true;
    }
    CHECK(found, "хороший кадр найден после испорченного");

    // Двухоктетный адрес: тот же поток при другом размере читается иначе, и это
    // именно та ошибка настройки, которая выглядит как «мусор вместо данных».
    as.reset();
    as.setAddressSize(2);
    as.push(fx, size_t(fn));
    const bool ok2 = as.next(f, note);
    CHECK(!ok2 || f.address != 3, "адрес в один октет не читается как два");
}

int main() {
    std::printf("=== Тесты МЭК 60870-5 (прикладной уровень) ===\n");
    testTypes();
    testParseSingle();
    testQualityBits();
    testSequence();
    testFloatAndTime();
    testTime56();
    testCommands();
    testBadFrames();
    testParams101();
    testPoints();
    testBinding();
    testCommandWrite();
    testProjectFile();
    testDescribe();
    testApciBuild();
    testApciAssembler();
    testT104Params();
    testFt12Build();
    testFt12Parse();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
