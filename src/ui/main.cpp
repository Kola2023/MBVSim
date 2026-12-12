// Главное окно MBVSim: меню, панель инструментов, строка состояния и
// менеджер докируемых панелей.
#include "dock.h"
#include "resource.h"
#include "ui.h"

#include <commdlg.h>
#include <shlwapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <cstring>

namespace ui {

DockHost g_dock;
int g_panelTree = 0, g_panelGrid = 0, g_panelMon = 0, g_panelEvents = 0, g_panelLog = 0,
    g_panelProps = 0;

static const wchar_t* kMainClass = L"MBVSimMain";
static HIMAGELIST g_tbImages = nullptr;   // значки панели инструментов
static HIMAGELIST g_tbImagesDisabled = nullptr, g_tbImagesOnAccent = nullptr;
static const UINT kTimerId = 1;

App& App::get() {
    static App a;
    return a;
}

// ======================================================== Преобразования =====
std::wstring toW(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

std::string toU8(const std::wstring& s) {
    if (s.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string u(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), int(s.size()), u.data(), n, nullptr, nullptr);
    return u;
}

std::wstring fmt(const wchar_t* f, ...) {
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, f);
    _vsnwprintf(buf, 1023, f, ap);
    va_end(ap);
    buf[1023] = 0;
    return buf;
}

// ============================================================ Оформление =====
// Общее оформление — src/ui/theme.cpp; здесь только то, что знает про окна MBVSim.
static void toolbarLoadIcons();
void paletteReload() {
    App& a = App::get();
    themeSetMode(a.themeMode);
    paletteRebuild();
    if (a.hMain) { applyWindowChrome(a.hMain); menuThemeApply(a.hMain); }
    toolbarLoadIcons();
    panelsThemeChanged();
    if (a.hMain)
        RedrawWindow(a.hMain, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    if (a.hMain) DrawMenuBar(a.hMain);
}

// ============================================================= Сообщения =====
void messageError(HWND p, const std::wstring& t) {
    MessageBoxW(p ? p : App::get().hMain, t.c_str(), L"MBVSim — ошибка", MB_ICONERROR | MB_OK);
}
void messageInfo(HWND p, const std::wstring& t) {
    MessageBoxW(p ? p : App::get().hMain, t.c_str(), L"MBVSim", MB_ICONINFORMATION | MB_OK);
}
bool askYesNo(HWND p, const std::wstring& t) {
    return MessageBoxW(p ? p : App::get().hMain, t.c_str(), L"MBVSim",
                       MB_ICONQUESTION | MB_YESNO) == IDYES;
}

// ========================================================== Строка статуса ===
// Своя строка состояния: плоская полоса в цвет оболочки, тонкая линия сверху,
// секции разделены лёгкими штрихами. Стандартный STATUSCLASSNAME рисует
// объёмные ячейки, которые в современном окне смотрятся чужеродно.
static const int kStatusParts = 5;
static std::wstring g_statusText[kStatusParts];
static const wchar_t* kStatusClass = L"MBVStatusBar";

// Правые границы секций; последняя — до края.
static void statusPartRects(HWND h, RECT* out) {
    RECT rc;
    GetClientRect(h, &rc);
    const int edges[kStatusParts] = {dpiScale(300), dpiScale(470), dpiScale(660),
                                     dpiScale(880), -1};
    int x = 0;
    for (int i = 0; i < kStatusParts; ++i) {
        const int right = (edges[i] < 0 || edges[i] > rc.right) ? rc.right : edges[i];
        out[i] = {x, rc.top, right, rc.bottom};
        x = right;
    }
}

// Секции строки состояния: первая — подсказки, основным цветом; остальные —
// фрагменты «подпись: значение» (theme.h, paintStatusText). Точки — у «Каналов
// активно» и «Симуляция».
static bool statusDotFor(const std::wstring& label, const std::wstring& value, COLORREF& c,
                         bool& ring) {
    const Palette& p = palette();
    if (label.rfind(L"Каналов", 0) == 0) {
        ring = (value == L"0");
        c = ring ? p.stopped : p.ok;
        return true;
    }
    if (label.rfind(L"Симуляция", 0) == 0) {
        ring = (value.find(L"ид") == std::wstring::npos);
        c = ring ? p.stopped : p.accent;
        return true;
    }
    return false;
}

static void statusPaintSection(HDC dc, const RECT& area, int index, const std::wstring& text) {
    if (index == 0) {
        RECT tr = area;
        SetTextColor(dc, palette().text);
        DrawTextW(dc, text.c_str(), -1, &tr,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
        return;
    }
    paintStatusText(dc, area, text, statusDotFor);
}

static LRESULT CALLBACK statusProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc0 = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        // Двойной буфер: секции перерисовываются пять раз в секунду, и без
        // буфера текст заметно мигает.
        HDC dc = CreateCompatibleDC(dc0);
        HBITMAP bmp = CreateCompatibleBitmap(dc0, rc.right, rc.bottom);
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        const Palette& p = palette();
        fillRect(dc, rc, p.chrome);
        RECT top = {rc.left, rc.top, rc.right, rc.top + 1};
        fillRect(dc, top, p.stroke);

        RECT parts[kStatusParts];
        statusPartRects(h, parts);
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(dc, uiFont());
        const int pad = dpiScale(12);
        for (int i = 0; i < kStatusParts; ++i) {
            RECT tr = parts[i];
            tr.left += pad;
            tr.right -= pad;
            tr.top += 1;
            statusPaintSection(dc, tr, i, g_statusText[i]);
            if (i + 1 < kStatusParts && parts[i].right < rc.right) {
                const int cy = (rc.top + 1 + rc.bottom) / 2, hh = dpiScale(6);
                RECT d = {parts[i].right, cy - hh, parts[i].right + 1, cy + hh};
                fillRect(dc, d, p.separator);
            }
        }
        SelectObject(dc, oldFont);
        BitBlt(dc0, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        EndPaint(h, &ps);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

static int statusHeight() { return dpiScale(28); }

void setStatusText(int part, const std::wstring& s) {
    App& a = App::get();
    if (part < 0 || part >= kStatusParts) return;
    if (g_statusText[part] == s) return;
    g_statusText[part] = s;
    if (a.hStatus) InvalidateRect(a.hStatus, nullptr, FALSE);
}

// ======================================================== Формат значений ====
std::wstring formatAddress(Table t, uint32_t addr, bool plcBase1) {
    if (plcBase1) {
        // Классическая запись ПЛК: 000001 / 100001 / 300001 / 400001.
        const unsigned base = (t == TBL_COIL) ? 0u : (t == TBL_DISCRETE) ? 100000u
                            : (t == TBL_INPUT) ? 300000u : 400000u;
        return fmt(L"%u", base + addr + 1);
    }
    return fmt(L"%u", addr);
}

std::wstring formatValue(const uint16_t* r, int count, Format f, ByteOrder o) {
    const int need = formatRegCount(f);
    if (count < need) return L"—";

    switch (f) {
    case FMT_HEX:
        return fmt(L"0x%04X", r[0]);
    case FMT_BINARY: {
        wchar_t b[20];
        for (int i = 0; i < 16; ++i) b[i] = ((r[0] >> (15 - i)) & 1) ? L'1' : L'0';
        b[16] = 0;
        return b;
    }
    case FMT_ASCII: {
        wchar_t b[4];
        const uint8_t hi = uint8_t(r[0] >> 8), lo = uint8_t(r[0] & 0xFF);
        b[0] = (hi >= 32 && hi < 127) ? wchar_t(hi) : L'.';
        b[1] = (lo >= 32 && lo < 127) ? wchar_t(lo) : L'.';
        b[2] = 0;
        return b;
    }
    default:
        break;
    }

    const double v = regsToValue(r, f, o);
    switch (f) {
        case FMT_FLOAT:  return fmt(L"%.6g", v);
        case FMT_DOUBLE: return fmt(L"%.10g", v);
        case FMT_SIGNED:
        case FMT_LONG:
        case FMT_LONGLONG:   return fmt(L"%lld", (long long)v);
        default:             return fmt(L"%llu", (unsigned long long)v);
    }
}

bool parseValue(const std::wstring& s, Format f, double& out) {
    std::wstring t = s;
    while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    if (t.empty()) return false;

    wchar_t* end = nullptr;
    if (t.size() > 2 && t[0] == L'0' && (t[1] == L'x' || t[1] == L'X')) {
        const unsigned long long v = wcstoull(t.c_str() + 2, &end, 16);
        if (end && *end) return false;
        out = double(v);
        return true;
    }
    if (t.size() > 2 && t[0] == L'0' && (t[1] == L'b' || t[1] == L'B')) {
        const unsigned long long v = wcstoull(t.c_str() + 2, &end, 2);
        if (end && *end) return false;
        out = double(v);
        return true;
    }
    if (f == FMT_FLOAT || f == FMT_DOUBLE) {
        // Принимаем и точку, и запятую как десятичный разделитель.
        for (auto& c : t) if (c == L',') c = L'.';
        const double v = wcstod(t.c_str(), &end);
        if (end && *end) return false;
        out = v;
        return true;
    }
    const long long v = wcstoll(t.c_str(), &end, 10);
    if (end && *end) return false;
    out = double(v);
    return true;
}

static void createStatusBar(HWND parent) {
    App& a = App::get();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = statusProc;
    wc.hInstance = a.hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kStatusClass;
    RegisterClassExW(&wc);
    a.hStatus = CreateWindowExW(0, kStatusClass, nullptr, WS_CHILD | WS_VISIBLE,
                                0, 0, 0, 0, parent, HMENU(INT_PTR(500)), a.hInst, nullptr);
    setStatusText(0, L"Готов");
}

// ======================================================= Панель инструментов =
// text — надпись на кнопке, icon — номер значка в полосе, tip — подсказка:
// она объясняет, что кнопка делает и когда доступна, а не повторяет надпись.
struct TbItem { int cmd; const wchar_t* text; int icon; const wchar_t* tip; };
static const TbItem kTb[] = {
    {IDM_FILE_NEW,     L"Создать", TBI_NEW,
     L"Новый проект (Ctrl+N). Текущий будет предложено сохранить."},
    {IDM_FILE_OPEN,    L"Открыть", TBI_OPEN,
     L"Открыть файл проекта .mbv (Ctrl+O)."},
    {IDM_FILE_SAVE,    L"Сохранить", TBI_SAVE,
     L"Сохранить проект (Ctrl+S): каналы, устройства, значения регистров, опросы и записи."},
    {0, nullptr, 0, nullptr},
    {IDM_RUN_START,    L"Запустить", TBI_PLAY,
     L"Запустить канал выбранного узла (F5).\nДля slave — открыть порт и начать отвечать, для master — начать опрос."},
    {IDM_RUN_STOP,     L"Остановить", TBI_STOP,
     L"Остановить канал выбранного узла (F6). Настройки и данные сохраняются."},
    {IDM_RUN_STARTALL, L"Запустить всё", TBI_PLAYALL,
     L"Запустить все включённые каналы проекта."},
    {IDM_RUN_STOPALL,  L"Остановить всё", TBI_STOPALL,
     L"Остановить все работающие каналы."},
    {0, nullptr, 0, nullptr},
    {IDM_EDIT_ADDLINK,   L"Канал", TBI_LINK,
     L"Новый канал связи: COM-порт (RTU/ASCII) или сеть (TCP-сервер либо TCP-клиент).\nРоль канала — slave (эмуляция) или master (опрос)."},
    {IDM_EDIT_ADDDEVICE, L"Устройство", TBI_DEVICE,
     L"Новое эмулируемое устройство на канале slave: свой Unit ID и свои таблицы 0x/1x/3x/4x."},
    {IDM_EDIT_ADDPOLL,   L"Опрос", TBI_POLL,
     L"Определение чтения для канала master: функция, адрес, количество и период.\nРезультат виден в таблице данных."},
    {IDM_EDIT_ADDWRITE,  L"Запись", TBI_WRITE,
     L"Определение записи для канала master — полный аналог опроса, только в обратную сторону.\nЗначения правятся прямо в таблице, отправка — по кнопке «Отправить» или по периоду."},
    {IDM_EDIT_ADDBLOCK,  L"Блок", TBI_BLOCK,
     L"Объявить диапазон адресов в таблице устройства: с какого адреса и сколько."},
    {0, nullptr, 0, nullptr},
    {IDM_EDIT_SENDWRITE,  L"Отправить", TBI_SEND,
     L"Отправить выбранное определение записи прямо сейчас (F9).\nКанал должен быть запущен."},
    {IDM_EDIT_PROPERTIES, L"Свойства", TBI_PROPS,
     L"Изменить выбранный узел дерева.\nНа узле проекта — переименовать проект."},
    {IDM_EDIT_DELETE,     L"Удалить", TBI_DELETE,
     L"Удалить выбранный узел дерева (Del)."},
    {0, nullptr, 0, nullptr},
    {IDM_RUN_SIMULATION,  L"Симуляция", TBI_SIM,
     L"Запустить или остановить симуляцию значений — все заданные законы сразу.\n"
     L"Кнопка нажата — значения меняются сами; отжата — стоят на месте.\n"
     L"Сами законы задаются в «Правка → Симуляция значений»."},
    {0, nullptr, 0, nullptr},
    {IDM_HELP_MANUAL,     L"Руководство", TBI_HELP,
     L"Открыть иллюстрированное руководство (F1)."},
};

// Поля кнопки и зазор между значком и подписью — общие для расчёта ширины
// и для отрисовки.
static int kTbPadL = 0, kTbPadR = 0, kTbGap = 0;

// Пересоздать полосы значков панели под текущую тему (и при смене темы).
static void toolbarLoadIcons() {
    App& a = App::get();
    if (g_tbImages) ImageList_Destroy(g_tbImages);
    if (g_tbImagesDisabled) ImageList_Destroy(g_tbImagesDisabled);
    if (g_tbImagesOnAccent) ImageList_Destroy(g_tbImagesOnAccent);
    g_tbImages         = loadIconStrip(IDR_TB20, IDR_TB40, 20, 40, ICON_THEME);
    g_tbImagesDisabled = loadIconStrip(IDR_TB20, IDR_TB40, 20, 40, ICON_DISABLED);
    g_tbImagesOnAccent = loadIconStrip(IDR_TB20, IDR_TB40, 20, 40, ICON_ON_ACCENT);
    if (a.hToolbar && g_tbImages) SendMessageW(a.hToolbar, TB_SETIMAGELIST, 0, LPARAM(g_tbImages));
}

static void createToolbar(HWND parent) {
    App& a = App::get();
    // Кнопка: [5][значок 20][4][подпись][7] — design-spec-v2 §3.
    kTbPadL = dpiScale(5);
    kTbPadR = dpiScale(7);
    kTbGap = dpiScale(4);
    // TBSTYLE_WRAPABLE: подписи оставляем у всех кнопок, а в узком окне панель
    // переносится на вторую строку вместо того, чтобы обрезать кнопки.
    a.hToolbar = CreateWindowExW(0, TOOLBARCLASSNAMEW, nullptr,
                                 WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST |
                                 TBSTYLE_TOOLTIPS | TBSTYLE_WRAPABLE | CCS_NODIVIDER |
                                 CCS_NOPARENTALIGN | CCS_NORESIZE,
                                 0, 0, 4000, 40, parent, HMENU(INT_PTR(501)), a.hInst, nullptr);
    // Кнопку, выключенную во время затухания подсветки, панель с анимацией
    // показывала включённой до следующего наведения (см. noFadeInstall).
    noFadeInstall(a.hToolbar);
    SendMessageW(a.hToolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    // Без TBSTYLE_EX_MIXEDBUTTONS: этот стиль включает «текст только у некоторых
    // кнопок», и подпись рисуется не у всех. Подписи нужны у всех кнопок.
    SendMessageW(a.hToolbar, TB_SETEXTENDEDSTYLE, 0, 0);
    applyFont(a.hToolbar);
    // Кнопки просторнее: высота 36 px по сетке 8 px, ширина каждой задаётся
    // явно по своему тексту (см. ниже) — панель считает её иначе, чем рисуем.
    SendMessageW(a.hToolbar, TB_SETBUTTONSIZE, 0, MAKELPARAM(dpiScale(32), dpiScale(32)));

    toolbarLoadIcons();
    HIMAGELIST il = g_tbImages;

    // Подписи кладём в собственную таблицу строк панели одним вызовом:
    // указатель в TBBUTTON::iString панель трактует то как строку, то как номер
    // в этой таблице, и часть кнопок оставалась без текста. Номер однозначен.
    std::wstring pool;
    for (const TbItem& it : kTb) {
        if (!it.cmd) continue;
        pool += it.text;
        pool.push_back(L'\0');
    }
    pool.push_back(L'\0');                       // двойной ноль закрывает список
    const int base = int(SendMessageW(a.hToolbar, TB_ADDSTRINGW, 0, LPARAM(pool.c_str())));

    std::vector<TBBUTTON> btns;
    int seen = 0;
    for (const TbItem& it : kTb) {
        TBBUTTON b{};
        if (!it.cmd) {
            b.fsStyle = BTNS_SEP;
            b.iBitmap = dpiScale(8);
        } else {
            b.idCommand = it.cmd;
            b.fsState = TBSTATE_ENABLED;
            // Симуляция — выключатель: по нажатию видно, работает она или нет.
            b.fsStyle = (it.cmd == IDM_RUN_SIMULATION ? BTNS_CHECK : BTNS_BUTTON) |
                        BTNS_SHOWTEXT;
            b.iBitmap = il ? it.icon : I_IMAGENONE;
            b.iString = (base >= 0) ? INT_PTR(base + seen) : INT_PTR(it.text);
            ++seen;
        }
        btns.push_back(b);
    }
    SendMessageW(a.hToolbar, TB_ADDBUTTONS, btns.size(), LPARAM(btns.data()));

    // Ширина кнопки = поля + значок + зазор + текст + поля, ровно как рисует
    // toolbarCustomDraw: тогда подпись никогда не обрезается многоточием.
    int iw = 0, ih = 0;
    if (il) ImageList_GetIconSize(il, &iw, &ih);
    HDC dc = GetDC(a.hToolbar);
    HGDIOBJ oldFont = SelectObject(dc, uiFont());
    for (const TbItem& it : kTb) {
        if (!it.cmd) continue;
        SIZE sz{};
        GetTextExtentPoint32W(dc, it.text, int(wcslen(it.text)), &sz);
        TBBUTTONINFOW bi{};
        bi.cbSize = sizeof(bi);
        bi.dwMask = TBIF_SIZE;
        bi.cx = WORD(kTbPadL + kTbPadR + (il ? iw + kTbGap : 0) + sz.cx);
        SendMessageW(a.hToolbar, TB_SETBUTTONINFOW, WPARAM(it.cmd), LPARAM(&bi));
    }
    SelectObject(dc, oldFont);
    ReleaseDC(a.hToolbar, dc);
    SendMessageW(a.hToolbar, TB_AUTOSIZE, 0, 0);
}

// Кнопки панели рисуем сами: стандартная отрисовка выводит подпись не у всех
// кнопок, и панель выглядит наполовину пустой. Заодно вид получается одинаковым
// при любой теме оформления.
static LRESULT toolbarCustomDraw(NMTBCUSTOMDRAW* cd) {
    const Palette& p = palette();
    HWND tb = cd->nmcd.hdr.hwndFrom;
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
        RECT all;
        GetClientRect(tb, &all);
        fillRect(cd->nmcd.hdc, all, p.chrome);
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    }
    if (cd->nmcd.dwDrawStage == CDDS_POSTPAINT) {
        // Разделители custom draw по элементам не получают — рисуем их здесь.
        drawToolbarSeparators(tb, cd->nmcd.hdc);
        return CDRF_DODEFAULT;
    }
    if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;

    const int cmd = int(cd->nmcd.dwItemSpec);
    const TbItem* item = nullptr;
    for (const TbItem& it : kTb) if (it.cmd == cmd) { item = &it; break; }
    if (!item) return CDRF_DODEFAULT;
    drawToolbarButton(cd->nmcd.hdc, cd->nmcd.rc, cd->nmcd.uItemState, g_tbImages,
                      g_tbImagesDisabled, g_tbImagesOnAccent, item->icon, item->text,
                      kTbPadL, kTbPadR, kTbGap);
    return CDRF_SKIPDEFAULT;
}

// Высота панели инструментов при заданной ширине: сначала задаём ширину, потом
// просим панель пересчитать перенос строк.
static int toolbarHeight(int width) {
    App& a = App::get();
    if (!a.hToolbar) return 0;
    SetWindowPos(a.hToolbar, nullptr, 0, 0, width, dpiScale(200),
                 SWP_NOZORDER | SWP_NOACTIVATE);
    SendMessageW(a.hToolbar, TB_AUTOSIZE, 0, 0);
    // Высоту берём по нижнему краю последней кнопки, а не по числу строк от
    // TB_GETROWS: при переносе панель считает строкой и разделитель, оставшийся
    // один в конце ряда, и под кнопками появлялась пустая полоса высотой в
    // строку.
    const int count = int(SendMessageW(a.hToolbar, TB_BUTTONCOUNT, 0, 0));
    int bottom = 0;
    for (int i = 0; i < count; ++i) {
        TBBUTTON b{};
        if (!SendMessageW(a.hToolbar, TB_GETBUTTON, WPARAM(i), LPARAM(&b))) continue;
        if (b.fsStyle & BTNS_SEP) continue;
        RECT br{};
        if (SendMessageW(a.hToolbar, TB_GETITEMRECT, WPARAM(i), LPARAM(&br)) && br.bottom > bottom)
            bottom = br.bottom;
    }
    if (bottom <= 0) bottom = dpiScale(32);
    // Панель 40: кнопки 32 и по 4 сверху и снизу (§3). Верхние 4 px — смещение
    // самой панели в окне, нижние прибавляем здесь.
    return bottom + dpiScale(8);
}

// Полоса под панелью инструментов: сама панель фон не стирает (TBSTYLE_FLAT),
// поэтому зазор между ней и доком закрашивает главное окно.
static int toolbarGap() { return dpiScale(2); }
static int g_tbHeight = 0;   // высота панели после последней раскладки


// ============================================================ Раскладка =====
static void layoutMain(HWND h) {
    App& a = App::get();
    RECT rc;
    GetClientRect(h, &rc);

    // Все три окна перемещаем одной транзакцией: при раздельных SetWindowPos
    // между ними успевает пройти перерисовка, и видно промежуточное состояние.
    const int tbH = toolbarHeight(rc.right);
    g_tbHeight = tbH;
    const int top = tbH + toolbarGap();
    int bottom = rc.bottom;
    const int sbH = a.hStatus ? statusHeight() : 0;
    bottom = rc.bottom - sbH;

    HDWP dwp = BeginDeferWindowPos(3);
    if (dwp && a.hToolbar)
        dwp = DeferWindowPos(dwp, a.hToolbar, nullptr, 0, dpiScale(4), rc.right, tbH - dpiScale(4),
                             SWP_NOZORDER | SWP_NOACTIVATE);
    if (dwp && g_dock.hwnd())
        dwp = DeferWindowPos(dwp, g_dock.hwnd(), nullptr, 0, top, rc.right, bottom - top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
    if (dwp && a.hStatus)
        dwp = DeferWindowPos(dwp, a.hStatus, nullptr, 0, bottom, rc.right, sbH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
    if (dwp) EndDeferWindowPos(dwp);
    if (a.hStatus) InvalidateRect(a.hStatus, nullptr, FALSE);

    // Перерисовать панель целиком после перемещения: сама она обновляет только
    // те кнопки, у которых менялось состояние, и остальные остаются
    // нарисованными по прежней раскладке — без подписей.
    if (a.hToolbar)
        RedrawWindow(a.hToolbar, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
}

// ======================================================== Состояние меню ====
void updateMenuState() {
    App& a = App::get();
    HMENU m = GetMenu(a.hMain);
    if (!m) return;

    // Канал есть у любого узла под ним. Раньше здесь перечислялись виды узлов,
    // и узлы точек МЭК, записей M-Bus, объектов BACnet и точек EtherNet/IP в
    // перечень не попали: при выборе такого узла «Запустить» и «Остановить»
    // гасли вместе с F5 и F6.
    const bool haveLink = a.sel.kind > SEL_ROOT && a.sel.linkId > 0;
    const bool running = haveLink && a.engine && a.engine->linkRunning(a.sel.linkId);

    EnableMenuItem(m, IDM_RUN_START, MF_BYCOMMAND | ((haveLink && !running) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_RUN_STOP,  MF_BYCOMMAND | (running ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_ADDBLOCK, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_SHEETS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_BITROWS, MF_BYCOMMAND |
                   (gridCanToggleBits() ? MF_ENABLED : MF_GRAYED));
    // Свойства значения и биты слова есть и у листа устройства, и у окна
    // опроса мастера.
    const bool sheet = (a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE);
    const bool words = gridShowsRegisters();
    EnableMenuItem(m, IDM_EDIT_REGPROPS, MF_BYCOMMAND |
                   ((sheet || ((a.sel.kind == SEL_POLL || a.sel.kind == SEL_WRITE) && words))
                        ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_BITS, MF_BYCOMMAND | (words ? MF_ENABLED : MF_GRAYED));
    // Формат и порядок байт в меню «Вид»: отмечен вид текущей строки.
    const bool typed = words;
    for (int i = 0; i < FMT_COUNT; ++i)
        EnableMenuItem(m, IDM_FMT_FIRST + i, MF_BYCOMMAND | (typed ? MF_ENABLED : MF_GRAYED));
    for (int i = 0; i < BO_COUNT; ++i)
        EnableMenuItem(m, IDM_ORD_FIRST + i, MF_BYCOMMAND | (typed ? MF_ENABLED : MF_GRAYED));
    CheckMenuRadioItem(m, IDM_FMT_FIRST, IDM_FMT_FIRST + FMT_COUNT - 1,
                       IDM_FMT_FIRST + int(a.gridFormat), MF_BYCOMMAND);
    CheckMenuRadioItem(m, IDM_ORD_FIRST, IDM_ORD_FIRST + BO_COUNT - 1,
                       IDM_ORD_FIRST + int(a.gridOrder), MF_BYCOMMAND);
    EnableMenuItem(m, IDM_EDIT_DELREGS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_SIM, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_FAULT, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_IECPOINTS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE ||
                     a.sel.kind == SEL_IECPOINTS) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_MBUSRECS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE ||
                     a.sel.kind == SEL_MBUSRECORDS) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_BACOBJECTS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE ||
                     a.sel.kind == SEL_BACOBJECTS) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_EIPPOINTS, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE ||
                     a.sel.kind == SEL_EIPPOINTS) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_WRITE, MF_BYCOMMAND | (a.sel.kind == SEL_POLL ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_SENDWRITE, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_WRITE || cmdCanSendCommand()) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_VALUE, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE ||
                     a.sel.kind == SEL_WRITE || a.sel.kind == SEL_IECPOINTS ||
                     a.sel.kind == SEL_MBUSRECORDS || a.sel.kind == SEL_BACOBJECTS ||
                     a.sel.kind == SEL_EIPPOINTS || a.sel.kind == SEL_POLL) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_FILL, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_CLEARDATA, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FILE_EXPORT_CSV, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FILE_IMPORT_CSV, MF_BYCOMMAND |
                   ((a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_EDIT_DELETE, MF_BYCOMMAND | (a.sel.kind > SEL_ROOT ? MF_ENABLED : MF_GRAYED));
    // На узле проекта «Свойства» открывает переименование, поэтому доступны и там.
    EnableMenuItem(m, IDM_EDIT_PROPERTIES, MF_BYCOMMAND |
                   (a.sel.kind >= SEL_ROOT ? MF_ENABLED : MF_GRAYED));

    CheckMenuItem(m, IDM_VIEW_DECODE,     MF_BYCOMMAND | (a.showDecode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_AUTOSCROLL, MF_BYCOMMAND | (a.autoScrollMon ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_PLCADDR,    MF_BYCOMMAND | (a.plcAddresses ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_QUALITY,    MF_BYCOMMAND | (a.showQuality ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(m, IDM_VIEW_THEME_SYSTEM, IDM_VIEW_THEME_DARK,
                       IDM_VIEW_THEME_SYSTEM + a.themeMode, MF_BYCOMMAND);
    CheckMenuItem(m, IDM_VIEW_TIME,       MF_BYCOMMAND | (a.showTime ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_RUN_SIMULATION,  MF_BYCOMMAND |
                  ((a.engine && a.engine->simulationEnabled()) ? MF_CHECKED : MF_UNCHECKED));

    CheckMenuItem(m, IDM_VIEW_TREE,    MF_BYCOMMAND | (g_dock.isVisible(g_panelTree) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_GRID,    MF_BYCOMMAND | (g_dock.isVisible(g_panelGrid) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_MONITOR, MF_BYCOMMAND | (g_dock.isVisible(g_panelMon) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_EVENTS,  MF_BYCOMMAND | (g_dock.isVisible(g_panelEvents) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_LOG,     MF_BYCOMMAND | (g_dock.isVisible(g_panelLog) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_VIEW_PROPS,   MF_BYCOMMAND | (g_dock.isVisible(g_panelProps) ? MF_CHECKED : MF_UNCHECKED));

    HWND tb = a.hToolbar;
    if (tb) {
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_RUN_START, MAKELONG(haveLink && !running, 0));
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_RUN_STOP, MAKELONG(running, 0));
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_EDIT_ADDBLOCK,
                     MAKELONG(a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE, 0));
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_EDIT_SENDWRITE,
                     MAKELONG(a.sel.kind == SEL_WRITE || cmdCanSendCommand(), 0));
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_EDIT_DELETE, MAKELONG(a.sel.kind > SEL_ROOT, 0));
        SendMessageW(tb, TB_ENABLEBUTTON, IDM_EDIT_PROPERTIES, MAKELONG(a.sel.kind >= SEL_ROOT, 0));
        SendMessageW(tb, TB_CHECKBUTTON, IDM_RUN_SIMULATION,
                     MAKELONG(a.engine && a.engine->simulationEnabled(), 0));

        // Кнопки, доступные всегда, тоже «трогаем»: подпись на кнопке панель
        // пересчитывает только при смене состояния, и без этого часть кнопок
        // остаётся с одним значком.
        static const int kAlways[] = {
            IDM_FILE_NEW, IDM_FILE_OPEN, IDM_FILE_SAVE, IDM_RUN_STARTALL, IDM_RUN_STOPALL,
            IDM_EDIT_ADDLINK, IDM_EDIT_ADDDEVICE, IDM_EDIT_ADDPOLL, IDM_EDIT_ADDWRITE,
            IDM_VIEW_CLEARMON, IDM_HELP_MANUAL,
        };
        static bool primed = false;
        if (!primed) {
            primed = true;
            for (int cmd : kAlways) {
                SendMessageW(tb, TB_ENABLEBUTTON, WPARAM(cmd), MAKELONG(FALSE, 0));
                SendMessageW(tb, TB_ENABLEBUTTON, WPARAM(cmd), MAKELONG(TRUE, 0));
            }
        }
    }
}

// ========================================================== Заголовок окна ===
void updateTitle() {
    App& a = App::get();
    std::wstring t = L"MBVSim — " + toW(a.proj.title);
    if (!a.proj.fileName.empty()) {
        // Только имя файла: полный путь в заголовке читать неудобно.
        std::wstring f = toW(a.proj.fileName);
        const size_t cut = f.find_last_of(L"\\/");
        if (cut != std::wstring::npos) f = f.substr(cut + 1);
        t += L" (" + f + L")";
    }
    if (a.proj.dirty) t += L" *";
    SetWindowTextW(a.hMain, t.c_str());
}

// ============================================================= Статистика ====
static void updateStatusBar() {
    App& a = App::get();
    int running = 0;
    uint64_t tx = 0, rx = 0, err = 0, exc = 0;
    {
        std::lock_guard g(a.proj.cfgMtx);
        for (const auto& l : a.proj.links) {
            LinkStats& s = a.proj.statsFor(l.id);
            if (s.running.load()) ++running;
            tx += s.tx.load();
            rx += s.rx.load();
            err += s.errCrc.load() + s.errTimeout.load() + s.errOther.load();
            exc += s.exceptions.load();
        }
    }
    setStatusText(1, fmt(L"Каналов активно: %d", running));
    setStatusText(2, fmt(L"Tx: %llu   Rx: %llu", (unsigned long long)tx, (unsigned long long)rx));
    setStatusText(3, fmt(L"Ошибок: %llu   Исключений: %llu",
                         (unsigned long long)err, (unsigned long long)exc));
    setStatusText(4, (a.engine && a.engine->simulationEnabled()) ? L"Симуляция: идёт"
                                                                 : L"Симуляция: остановлена");
}

// ==================================================== Подсказки к командам ===
// Пояснение к пункту меню показывается в строке состояния, пока пункт
// подсвечен. Тексты держим в одной таблице — они же идут в руководство.
struct CmdHint { int cmd; const wchar_t* text; };
static const CmdHint kHints[] = {
    {IDM_FILE_NEW,      L"Начать новый проект: один канал и одно устройство по умолчанию"},
    {IDM_FILE_OPEN,     L"Открыть сохранённый проект .mbv"},
    {IDM_FILE_SAVE,     L"Сохранить проект: каналы, устройства, значения, опросы и записи"},
    {IDM_FILE_SAVEAS,   L"Сохранить проект под другим именем"},
    {IDM_FILE_IMPORT_MB, L"Прочитать файл Modbus Poll (.mbp) или Modbus Slave (.mbs)"},
    {IDM_FILE_IMPORT_CSV, L"Загрузить значения регистров выбранной таблицы из CSV"},
    {IDM_FILE_EXPORT_CSV, L"Выгрузить значения регистров выбранной таблицы в CSV"},
    {IDM_FILE_EXPORT_TRAFFIC, L"Сохранить журнал обмена в текстовый файл"},
    {IDM_FILE_EXIT,     L"Выйти из программы"},

    {IDM_EDIT_ADDLINK,  L"Новый канал: COM-порт или сеть, роль slave (эмуляция) или master (опрос)"},
    {IDM_EDIT_ADDDEVICE, L"Новое эмулируемое устройство со своим Unit ID на канале slave"},
    {IDM_EDIT_ADDPOLL,  L"Новое определение чтения для канала master: что, откуда и как часто читать"},
    {IDM_EDIT_ADDWRITE, L"Новое определение записи: что, куда и когда писать. Значения правятся в таблице"},
    {IDM_EDIT_ADDBLOCK, L"Объявить несколько значений подряд: тип, порядок байт и пояснение задаются сразу всем"},
    {IDM_EDIT_SHEETS, L"Какие таблицы (листы) есть у этого устройства: лист можно завести пустым или удалить целиком"},
    {IDM_EDIT_REGPROPS, L"Адрес, тип, порядок байт и комментарий выбранного регистра"},
    {IDM_EDIT_BITS, L"Разложить регистр на шестнадцать битов: щёлкать признаки и писать слово обратно"},
    {IDM_EDIT_DELREGS, L"Удалить выбранные в окне данных регистры"},
    {IDM_EDIT_ADDRESS, L"Задать адрес регистру прямо в ячейке"},
    {IDM_EDIT_COMMENT, L"Задать пояснение к регистру прямо в ячейке"},
    {IDM_EDIT_BITROWS, L"Разложить слово на шестнадцать битов прямо в таблице: каждый бит "
                       L"своей строкой, переключается щелчком. Только для значения в один регистр"},
    {IDM_EDIT_PROPERTIES, L"Изменить выбранный узел дерева; на узле проекта — переименовать проект"},
    {IDM_EDIT_DELETE,   L"Удалить выбранный узел дерева"},
    {IDM_EDIT_SIM,      L"Автоматически менять значения: пила, синус, случайное и другие законы"},
    {IDM_EDIT_IECPOINTS, L"Список объектов информации МЭК 60870-5 этого устройства: "
                         L"адреса IOA, типы и привязка к таблицам Modbus"},
    {IDM_EDIT_BACOBJECTS, L"Объекты BACnet этого устройства: аналоговые и двоичные входы и выходы, "
                          L"уставки, единицы, массив приоритетов и привязка к таблицам Modbus"},
    {IDM_RUN_BACSCAN, L"Найти приборы BACnet в сети: Who-Is по диапазону номеров, ответившие "
                      L"добавляются устройствами канала"},
    {IDM_EDIT_EIPPOINTS, L"Точки EtherNet/IP этого устройства: атрибуты CIP, места в сборках и "
                         L"теги Logix, их типы и привязка к таблицам Modbus"},
    {IDM_RUN_EIPSCAN, L"Найти приборы EtherNet/IP: ListIdentity по UDP, ответившие добавляются "
                      L"устройствами канала"},
    {IDM_EDIT_MBUSRECS, L"Записи M-Bus этого устройства: величины с единицами, архивы, тарифы, "
                        L"привязка к таблицам Modbus, а также вторичный адрес прибора"},
    {IDM_RUN_MBUSSCAN,  L"Найти приборы M-Bus на линии перебором адресов и добавить их в проект"},
    {IDM_RUN_MBPSCAN,   L"Найти узлы Modbus Plus: по одному запросу на чтение на каждый адрес диапазона, "
                        L"при полном поиске — и за найденными мостами"},
    {IDM_EDIT_FAULT,    L"Имитировать неисправности: задержки, потери кадров, порча CRC, коды исключений"},
    {IDM_EDIT_VALUE,    L"Изменить значение в выбранной строке таблицы (F2)"},
    {IDM_EDIT_SENDWRITE, L"Отправить определение записи прямо сейчас, а у мастера МЭК и M-Bus — "
                         L"команду в выбранную точку или прибору (F9)"},
    {IDM_EDIT_WRITE,    L"Отправить одиночную команду записи, не создавая определения"},
    {IDM_EDIT_FILL,     L"Заполнить диапазон адресов одним значением или последовательностью"},
    {IDM_EDIT_CLEARDATA, L"Обнулить все таблицы выбранного устройства"},

    {IDM_RUN_START,     L"Запустить канал выбранного узла"},
    {IDM_RUN_STOP,      L"Остановить канал выбранного узла"},
    {IDM_RUN_STARTALL,  L"Запустить все включённые каналы"},
    {IDM_RUN_STOPALL,   L"Остановить все каналы"},
    {IDM_RUN_SIMULATION, L"Включить или выключить работу всех законов симуляции"},
    {IDM_RUN_RESETCOUNTERS, L"Обнулить счётчики кадров, ошибок и исключений"},
    {IDM_RUN_INTERROGATE, L"Перечитать всё сразу: однократные определения и очередной цикл остальных"},
    {IDM_VIEW_EVENTS, L"Панель «События»: что и когда изменилось, а не какие кадры пролетели"},

    {IDM_VIEW_TREE,     L"Показать или скрыть панель «Проект»"},
    {IDM_VIEW_GRID,     L"Показать или скрыть панель «Данные»"},
    {IDM_VIEW_MONITOR,  L"Показать или скрыть панель «Монитор обмена»"},
    {IDM_VIEW_LOG,      L"Показать или скрыть панель «Журнал»"},
    {IDM_VIEW_PROPS,    L"Показать или скрыть панель «Свойства»"},
    {IDM_VIEW_RESETLAYOUT, L"Вернуть панели на места по умолчанию"},
    {IDM_VIEW_DECODE,   L"Показывать в мониторе разбор кадра словами, а не только байты"},
    {IDM_VIEW_AUTOSCROLL, L"Прокручивать монитор к новым записям автоматически"},
    {IDM_VIEW_PLCADDR,  L"Показывать адреса в записи ПЛК: 400001 вместо 0"},
    {IDM_VIEW_CLEARMON, L"Очистить журнал обмена"},

    {IDM_HELP_MANUAL,   L"Открыть иллюстрированное руководство"},
    {IDM_HELP_QUICKSTART, L"Короткая памятка: с чего начать"},
    {IDM_HELP_ABOUT,    L"Сведения о программе"},
};

static void showMenuHint(WPARAM w, LPARAM l) {
    const UINT flags = HIWORD(w);
    if (flags == 0xFFFF && !l) { setStatusText(0, L"Готов"); return; }   // меню закрылось
    if (flags & (MF_POPUP | MF_SEPARATOR)) { setStatusText(0, L""); return; }
    const int cmd = int(LOWORD(w));
    for (const CmdHint& h : kHints)
        if (h.cmd == cmd) { setStatusText(0, h.text); return; }
    if (cmd >= IDM_FMT_FIRST && cmd < IDM_FMT_FIRST + FMT_COUNT) {
        setStatusText(0, L"Тип значения для выделенных строк таблицы данных; без выделения — "
                         L"для всего опроса");
        return;
    }
    if (cmd >= IDM_ORD_FIRST && cmd < IDM_ORD_FIRST + BO_COUNT) {
        setStatusText(0, L"Порядок слов и байт для выделенных значений длиннее одного регистра");
        return;
    }
    setStatusText(0, L"");
}

// ============================================================== Настройки ====
static std::wstring exeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring s = buf;
    const size_t p = s.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? L"." : s.substr(0, p);
}

// Окно было развёрнуто на весь экран при прошлом выходе.
static bool g_startMaximized = false;

static void saveSettings() {
    App& a = App::get();
    const std::wstring& ini = a.iniPath;
    const std::string layout = g_dock.saveLayout();
    WritePrivateProfileStringW(L"layout", L"dock", toW(layout).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"view", L"decode", a.showDecode ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"view", L"autoscroll", a.autoScrollMon ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"view", L"plcaddr", a.plcAddresses ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"view", L"quality", a.showQuality ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"view", L"theme", std::to_wstring(a.themeMode).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"view", L"time", a.showTime ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"view", L"format", fmt(L"%d", int(a.gridFormat)).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"view", L"order", fmt(L"%d", int(a.gridOrder)).c_str(), ini.c_str());

    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (GetWindowPlacement(a.hMain, &wp)) {
        WritePrivateProfileStringW(L"window", L"place",
            fmt(L"%d,%ld,%ld,%ld,%ld", int(wp.showCmd),
                wp.rcNormalPosition.left, wp.rcNormalPosition.top,
                wp.rcNormalPosition.right, wp.rcNormalPosition.bottom).c_str(), ini.c_str());
    }
}

static void loadSettings() {
    App& a = App::get();
    const std::wstring& ini = a.iniPath;
    wchar_t buf[2048];
    GetPrivateProfileStringW(L"layout", L"dock", L"", buf, 2048, ini.c_str());
    if (buf[0]) g_dock.loadLayout(toU8(buf));
    a.showDecode    = GetPrivateProfileIntW(L"view", L"decode", 1, ini.c_str()) != 0;
    a.autoScrollMon = GetPrivateProfileIntW(L"view", L"autoscroll", 1, ini.c_str()) != 0;
    a.plcAddresses  = GetPrivateProfileIntW(L"view", L"plcaddr", 0, ini.c_str()) != 0;
    a.showQuality   = GetPrivateProfileIntW(L"view", L"quality", 1, ini.c_str()) != 0;
    a.themeMode     = int(GetPrivateProfileIntW(L"view", L"theme", 0, ini.c_str()));
    if (a.themeMode < 0 || a.themeMode > 2) a.themeMode = 0;
    paletteReload();
    a.showTime      = GetPrivateProfileIntW(L"view", L"time", 1, ini.c_str()) != 0;
    a.gridFormat    = Format(GetPrivateProfileIntW(L"view", L"format", FMT_UNSIGNED, ini.c_str()));
    a.gridOrder     = ByteOrder(GetPrivateProfileIntW(L"view", L"order", BO_BIG, ini.c_str()));
    if (a.gridFormat >= FMT_COUNT) a.gridFormat = FMT_UNSIGNED;
    if (a.gridOrder >= BO_COUNT) a.gridOrder = BO_BIG;

    GetPrivateProfileStringW(L"window", L"place", L"", buf, 2048, ini.c_str());
    if (buf[0]) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        int sc = 0;
        long l = 0, t = 0, r = 0, b = 0;
        if (swscanf(buf, L"%d,%ld,%ld,%ld,%ld", &sc, &l, &t, &r, &b) == 5 && r > l && b > t) {
            // Здесь только место и размер; показывает окно wWinMain, когда
            // панели и дерево уже готовы. Раньше окно показывал сам
            // SetWindowPlacement — пустым, до раскладки, — а следом
            // ShowWindow(SW_SHOWNORMAL) возвращал развёрнутое окно к обычному
            // размеру: «развернуто на весь экран» не запоминалось.
            wp.showCmd = SW_HIDE;
            wp.rcNormalPosition = {l, t, r, b};
            SetWindowPlacement(a.hMain, &wp);
            g_startMaximized = (sc == SW_SHOWMAXIMIZED);
        }
    }
}

// ========================================================== Обработка меню ===
static void onCommand(HWND h, int id) {
    App& a = App::get();
    switch (id) {
    case IDM_FILE_NEW:      cmdNewProject(); break;
    case IDM_FILE_OPEN:     cmdOpenProject(); break;
    case IDM_FILE_SAVE:     cmdSaveProject(false); break;
    case IDM_FILE_SAVEAS:   cmdSaveProject(true); break;
    case IDM_FILE_EXPORT_CSV: cmdExportCsv(); break;
    case IDM_FILE_IMPORT_CSV: cmdImportCsv(); break;
    case IDM_FILE_EXPORT_TRAFFIC: cmdExportTraffic(); break;
    case IDM_FILE_IMPORT_MB: cmdImportModbusFile(); break;
    case IDM_FILE_EXIT:     PostMessageW(h, WM_CLOSE, 0, 0); break;

    case IDM_EDIT_ADDLINK:   cmdAddLink(); break;
    case IDM_EDIT_ADDDEVICE: cmdAddDevice(); break;
    case IDM_EDIT_ADDPOLL:   cmdAddPoll(); break;
    case IDM_EDIT_ADDWRITE:  cmdAddWriteDef(); break;
    case IDM_EDIT_SENDWRITE:
        if (a.sel.kind == SEL_WRITE) cmdSendWriteDef();
        else                         cmdSendCommand();
        break;
    case IDM_EDIT_VALUE:     gridEditSelected(); break;
    case IDM_EDIT_ADDBLOCK:  cmdAddBlock(); break;
    case IDM_EDIT_SHEETS:    cmdSheets(); break;
    case IDM_EDIT_REGPROPS:  cmdRegisterProps(); break;
    case IDM_EDIT_BITS:      cmdWordBits(); break;
    case IDM_EDIT_DELREGS:   cmdDeleteRegisters(); break;
    case IDM_EDIT_ADDRESS:   gridEditAddress(); break;
    case IDM_EDIT_COMMENT:   gridEditComment(); break;
    case IDM_EDIT_BITROWS:   gridToggleBits(); break;
    case IDM_EDIT_PROPERTIES: cmdEditSelected(); break;
    case IDM_EDIT_DELETE:     cmdDeleteSelected(); break;
    case IDM_EDIT_SIM:   cmdEditSim(); break;
    case IDM_EDIT_IECPOINTS: cmdEditIecPoints(); break;
    case IDM_EDIT_MBUSRECS:  cmdEditMbusRecords(); break;
    case IDM_EDIT_BACOBJECTS: cmdEditBacObjects(); break;
    case IDM_RUN_BACSCAN:    cmdBacScan(); break;
    case IDM_EDIT_EIPPOINTS: cmdEditEipPoints(); break;
    case IDM_RUN_EIPSCAN:    cmdEipScan(); break;
    case IDM_RUN_MBPSCAN:    cmdMbpScan(); break;
    case IDM_RUN_MBUSSCAN:   cmdMbusScan(); break;
    case IDM_EDIT_FAULT: cmdEditFault(); break;
    case IDM_EDIT_WRITE: cmdWriteDialog(); break;
    case IDM_EDIT_FILL:  cmdFillBlock(); break;
    case IDM_EDIT_CLEARDATA: cmdClearDeviceData(); break;

    case IDM_RUN_START:    cmdStartSelected(); break;
    case IDM_RUN_STOP:     cmdStopSelected(); break;
    case IDM_RUN_STARTALL: cmdStartAll(); break;
    case IDM_RUN_STOPALL:  cmdStopAll(); break;
    case IDM_RUN_RESETCOUNTERS: cmdResetCounters(); break;
    case IDM_RUN_INTERROGATE:   cmdInterrogate(); break;
    case IDM_RUN_SIMULATION:
        if (a.engine) a.engine->setSimulationEnabled(!a.engine->simulationEnabled());
        break;

    case IDM_VIEW_TREE:    g_dock.setVisible(g_panelTree, !g_dock.isVisible(g_panelTree)); break;
    case IDM_VIEW_GRID:    g_dock.setVisible(g_panelGrid, !g_dock.isVisible(g_panelGrid)); break;
    case IDM_VIEW_MONITOR: g_dock.setVisible(g_panelMon, !g_dock.isVisible(g_panelMon)); break;
    case IDM_VIEW_EVENTS:  g_dock.setVisible(g_panelEvents, !g_dock.isVisible(g_panelEvents)); break;
    case IDM_VIEW_LOG:     g_dock.setVisible(g_panelLog, !g_dock.isVisible(g_panelLog)); break;
    case IDM_VIEW_PROPS:   g_dock.setVisible(g_panelProps, !g_dock.isVisible(g_panelProps)); break;
    case IDM_VIEW_RESETLAYOUT: g_dock.resetLayout(); break;
    case IDM_VIEW_DECODE:      a.showDecode = !a.showDecode; monitorRefresh(); break;
    case IDM_VIEW_AUTOSCROLL:  a.autoScrollMon = !a.autoScrollMon; break;
    case IDM_VIEW_PLCADDR:     a.plcAddresses = !a.plcAddresses; gridRefresh(true); break;
    case IDM_VIEW_QUALITY:     a.showQuality  = !a.showQuality;  gridRefresh(true); break;
    case IDM_VIEW_THEME_SYSTEM: a.themeMode = 0; paletteReload(); break;
    case IDM_VIEW_THEME_LIGHT:  a.themeMode = 1; paletteReload(); break;
    case IDM_VIEW_THEME_DARK:   a.themeMode = 2; paletteReload(); break;
    case IDM_VIEW_TIME:        a.showTime     = !a.showTime;     gridRefresh(true); break;
    case IDM_VIEW_CLEARMON:    monitorClear();
                               a.proj.events.clear();  eventsRefresh();  break;

    case IDM_HELP_MANUAL:     cmdShowManual(); break;
    case IDM_HELP_QUICKSTART: cmdQuickStart(); break;
    case IDM_HELP_ABOUT:  dlgAbout(h); break;

    default:
        // То же, что списки «Тип» и «Порядок байт» над таблицей данных.
        if (id >= IDM_FMT_FIRST && id < IDM_FMT_FIRST + FMT_COUNT)
            gridSetFormat(Format(id - IDM_FMT_FIRST));
        else if (id >= IDM_ORD_FIRST && id < IDM_ORD_FIRST + BO_COUNT)
            gridSetOrder(ByteOrder(id - IDM_ORD_FIRST));
        break;
    }
    updateMenuState();
    updateTitle();
}

// ============================================================ Окно ==========
static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App& a = App::get();
    switch (m) {
    case WM_CREATE: {
        a.hMain = h;
        themeSetDpi(int(GetDpiForWindow(h)));
        applyWindowChrome(h);
        menuThemeApply(h);
        createToolbar(h);
        createStatusBar(h);
        g_dock.create(h, a.hInst);

        g_panelTree  = g_dock.addPanel(L"Проект",         createTreePanel(g_dock.hwnd()),    DZ_LEFT);
        g_panelGrid  = g_dock.addPanel(L"Данные",         createGridPanel(g_dock.hwnd()),    DZ_CENTER);
        g_panelProps = g_dock.addPanel(L"Свойства",       createPropsPanel(g_dock.hwnd()),   DZ_RIGHT);
        g_panelMon   = g_dock.addPanel(L"Монитор обмена", createMonitorPanel(g_dock.hwnd()), DZ_BOTTOM);
        g_panelEvents= g_dock.addPanel(L"События",        createEventsPanel(g_dock.hwnd()),  DZ_BOTTOM);
        g_panelLog   = g_dock.addPanel(L"Журнал",         createLogPanel(g_dock.hwnd()),     DZ_BOTTOM);

        layoutMain(h);
        SetTimer(h, kTimerId, a.refreshMs, nullptr);
        return 0;
    }

    case WM_SIZE:
        layoutMain(h);
        return 0;

    case WM_MEASUREITEM:
        if (menuThemeMeasure(reinterpret_cast<MEASUREITEMSTRUCT*>(l))) return TRUE;
        break;
    case WM_DRAWITEM:
        if (menuThemeDraw(reinterpret_cast<DRAWITEMSTRUCT*>(l))) return TRUE;
        break;
    case WM_NCPAINT: {
        const LRESULT r = DefWindowProcW(h, m, w, l);
        menuThemeFixNc(h);
        return r;
    }
    case WM_NCACTIVATE: {
        const LRESULT r = DefWindowProcW(h, m, w, l);
        menuThemeFixNc(h);
        return r;
    }

    // Клиентскую область почти целиком закрывают панель инструментов, док и
    // строка состояния; закрашиваем только зазор под панелью инструментов —
    // заливка всего окна давала мерцание.
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        // Полоса над панелью инструментов (4 px) и зазор под ней.
        RECT top = {0, 0, rc.right, dpiScale(4)};
        fillRect(HDC(w), top, palette().chrome);
        RECT gap = {0, g_tbHeight, rc.right, g_tbHeight + toolbarGap()};
        fillRect(HDC(w), gap, palette().chrome);
        return 1;
    }

    // Пользователь переключил светлую/тёмную тему или контрастность —
    // перечитать палитру и перерисовать всё.
    case WM_SETTINGCHANGE:
        if (l && lstrcmpiW(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet") == 0)
            paletteReload();
        break;
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        paletteReload();
        break;

    case WM_TIMER:
        if (w == kTimerId) {
            panelsTick();
            updateStatusBar();
        }
        return 0;

    case WM_COMMAND:
        // Del с клавиатуры в таблице данных удаляет регистры листа, а в окне
        // опроса, записи или точек ему удалять нечего: узел дерева удаляется
        // клавишей только из самого дерева (кнопкой и из меню — как прежде).
        if (HIWORD(w) == 1 && LOWORD(w) == IDM_EDIT_DELETE && gridHasFocus() &&
            a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE)
            return 0;
        if (HIWORD(w) == 0 || HIWORD(w) == 1) onCommand(h, LOWORD(w));
        return 0;

    case WM_MENUSELECT:
        showMenuHint(w, l);
        return 0;

    case WM_EXITMENULOOP:
        setStatusText(0, L"Готов");
        return 0;

    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->code == TTN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMTTDISPINFOW*>(l);
            for (const TbItem& it : kTb)
                if (it.cmd && UINT_PTR(it.cmd) == di->hdr.idFrom) {
                    di->lpszText = const_cast<wchar_t*>(it.tip ? it.tip : it.text);
                    break;
                }
            return 0;
        }
        if (nm->code == NM_CUSTOMDRAW && nm->hwndFrom == a.hToolbar)
            return toolbarCustomDraw(reinterpret_cast<NMTBCUSTOMDRAW*>(l));
        break;
    }

    case WM_DPICHANGED: {
        themeSetDpi(HIWORD(w));
        RECT* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layoutMain(h);
        return 0;
    }

    case WM_CLOSE:
        if (a.proj.dirty) {
            const int r = MessageBoxW(h, L"Проект изменён. Сохранить перед выходом?",
                                      L"MBVSim", MB_ICONQUESTION | MB_YESNOCANCEL);
            if (r == IDCANCEL) return 0;
            if (r == IDYES && !cmdSaveProject(false)) return 0;
        }
        saveSettings();
        if (a.engine) a.engine->stopAll();
        DestroyWindow(h);
        return 0;

    case WM_DESTROY:
        KillTimer(h, kTimerId);
        a.engine.reset();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace ui

// ============================================================== WinMain =====
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR cmdLine, int showCmd) {
    using namespace ui;

    INITCOMMONCONTROLSEX ic{sizeof(ic),
                            ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES |
                            ICC_TREEVIEW_CLASSES | ICC_UPDOWN_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    dialogThemeInstall();

    App& a = App::get();
    a.hInst = hInst;
    a.iniPath = exeDir() + L"\\MBVSim.ini";

    std::string netErr;
    netStartup(netErr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    // Без CS_HREDRAW/CS_VREDRAW: иначе при каждом шаге изменения размера
    // Windows объявляет недействительной всю клиентскую область, и панели
    // перерисовываются поверх ещё не перемещённых — это и видно как «баг».
    wc.style = 0;
    wc.lpfnWndProc = mainProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(palette().chrome);
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MAINMENU);
    wc.lpszClassName = kMainClass;
    if (!RegisterClassExW(&wc)) {
        MessageBoxW(nullptr, L"Не удалось зарегистрировать класс окна", L"MBVSim", MB_ICONERROR);
        return 1;
    }

    HWND h = CreateWindowExW(0, kMainClass, L"MBVSim",
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, dpiScale(1180), dpiScale(760),
                             nullptr, nullptr, hInst, nullptr);
    if (!h) {
        MessageBoxW(nullptr, L"Не удалось создать главное окно", L"MBVSim", MB_ICONERROR);
        return 1;
    }

    a.engine = std::make_unique<Engine>(a.proj);
    // Медленное — в фон, чтобы окно и диалоги не ждали: список COM-портов
    // (пробное открытие портов) и загрузка драйвера Modbus Plus (netlib.dll
    // тянет за собой драйвер Cyberlogic с его проверкой лицензии).
    portsRefreshAsync();
    std::thread([] { mbPlusAvailable(); }).detach();
    loadSettings();
    layoutMain(h);
    g_dock.relayout();

    // Пустой проект по умолчанию: один канал TCP-сервер и одно устройство —
    // чтобы программа сразу была готова к работе.
    projectDefaults();
    treeRebuild();
    updateMenuState();
    updateTitle();

    // Развёрнутое в прошлый раз окно открываем развёрнутым — если запуск не
    // просит иного (ярлык «свёрнутое в значок» остаётся в силе).
    const bool plainShow = showCmd == SW_SHOWNORMAL || showCmd == SW_SHOWDEFAULT || showCmd == SW_SHOW;
    ShowWindow(h, (g_startMaximized && plainShow) ? SW_SHOWMAXIMIZED : showCmd);
    UpdateWindow(h);

    // Файл проекта из командной строки.
    if (cmdLine && *cmdLine) {
        std::wstring p = cmdLine;
        if (p.size() > 1 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
        std::wstring err;
        if (!projectLoad(p, err)) messageError(h, err);
        else { treeRebuild(); updateTitle(); }
    }

    HACCEL acc = LoadAcceleratorsW(hInst, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // Клавиши, которые должны дойти до самих панелей (Enter в дереве и в
        // таблице), и Del, который вне дерева и таблицы — обычная клавиша
        // правки, а не команда «Удалить».
        if (panelsPreTranslate(msg)) continue;
        const bool plainDelete = msg.message == WM_KEYDOWN && msg.wParam == VK_DELETE &&
                                 !panelsWantDelete();
        if (!plainDelete && acc && TranslateAcceleratorW(h, acc, &msg)) continue;
        if (IsDialogMessageW(h, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    netCleanup();
    return int(msg.wParam);
}
