// Оформление MBVSim 3 — общее для MBVSim и MBVGate: палитра v2 (светлая,
// тёмная, высокая контрастность), шрифты, сглаженные фигуры, перекраска
// значков, заголовок окна (DWM), строка меню, диалоги, кнопка панели
// инструментов, строка состояния. См. design/design-spec-v2.md.
#include "theme.h"

#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace ui {

// ============================================================ Оформление =====
static HFONT g_font = nullptr, g_fontBold = nullptr, g_mono = nullptr;
static int   g_dpi = 96;
static int   g_themeMode = 0;   // 0 — как в системе, 1 — светлая, 2 — тёмная

void themeSetDpi(int dpi) { g_dpi = dpi > 0 ? dpi : 96; }
int  themeDpi() { return g_dpi; }
void themeSetMode(int mode) { g_themeMode = (mode >= 0 && mode <= 2) ? mode : 0; }
int  themeMode() { return g_themeMode; }

int dpiScale(int v) { return MulDiv(v, g_dpi, 96); }

// Установлен ли шрифт с таким именем: CreateFont молча подставляет замену,
// а нам нужно знать, есть ли именно он.
static int CALLBACK fontEnumProc(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) {
    *reinterpret_cast<bool*>(p) = true;
    return 0;
}
static bool fontInstalled(const wchar_t* face) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &lf, fontEnumProc, LPARAM(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}

// Шрифт оболочки: Segoe UI 9 pt — стандарт Windows с Vista по 11. Если его
// нет (старые системы, Wine), берём системный шрифт сообщений.
static LOGFONTW uiLogFont() {
    LOGFONTW lf{};
    if (fontInstalled(L"Segoe UI")) {
        lf.lfHeight = -MulDiv(9, g_dpi, 72);
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy(lf.lfFaceName, L"Segoe UI");
    } else {
        NONCLIENTMETRICSW m{};
        m.cbSize = sizeof(m);
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0);
        lf = m.lfMessageFont;
    }
    return lf;
}

HFONT uiFont() {
    if (!g_font) {
        LOGFONTW lf = uiLogFont();
        g_font = CreateFontIndirectW(&lf);
    }
    return g_font;
}

HFONT uiFontBold() {
    if (!g_fontBold) {
        LOGFONTW lf = uiLogFont();
        // У Segoe UI есть полужирное начертание Semibold — оно спокойнее Bold.
        lf.lfWeight = fontInstalled(L"Segoe UI Semibold") ? FW_SEMIBOLD : FW_BOLD;
        if (lf.lfWeight == FW_SEMIBOLD) wcscpy(lf.lfFaceName, L"Segoe UI Semibold");
        g_fontBold = CreateFontIndirectW(&lf);
    }
    return g_fontBold;
}

HFONT monoFont() {
    if (!g_mono) {
        LOGFONTW lf{};
        lf.lfHeight = -dpiScale(12);
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        // Cascadia Mono — моноширинный шрифт Windows 11; дальше по старшинству.
        const wchar_t* faces[] = {L"Cascadia Mono", L"Consolas", L"Courier New"};
        for (const wchar_t* f : faces) {
            if (!fontInstalled(f)) continue;
            wcscpy(lf.lfFaceName, f);
            g_mono = CreateFontIndirectW(&lf);
            if (g_mono) break;
        }
        if (!g_mono) {
            wcscpy(lf.lfFaceName, L"Courier New");
            g_mono = CreateFontIndirectW(&lf);
        }
    }
    return g_mono;
}

static HFONT g_fontTitle = nullptr, g_fontTitleRegular = nullptr;

HFONT uiFontTitle() {
    if (!g_fontTitle) {
        LOGFONTW lf = uiLogFont();
        lf.lfHeight = -dpiScale(14);
        lf.lfWeight = fontInstalled(L"Segoe UI Semibold") ? FW_SEMIBOLD : FW_BOLD;
        if (lf.lfWeight == FW_SEMIBOLD) wcscpy(lf.lfFaceName, L"Segoe UI Semibold");
        g_fontTitle = CreateFontIndirectW(&lf);
    }
    return g_fontTitle;
}

HFONT uiFontTitleRegular() {
    if (!g_fontTitleRegular) {
        LOGFONTW lf = uiLogFont();
        lf.lfHeight = -dpiScale(14);
        g_fontTitleRegular = CreateFontIndirectW(&lf);
    }
    return g_fontTitleRegular;
}

void applyFont(HWND h) { SendMessageW(h, WM_SETFONT, WPARAM(uiFont()), TRUE); }

// Палитра v2 — design/design-spec-v2.md §1. Нейтральные серые Windows 11,
// акцент Windows по умолчанию, светлая и тёмная тема; при высокой
// контрастности — только системные цвета.
static Palette g_palette{};
static bool    g_paletteInit = false;

bool systemAppsDark() {
    DWORD light = 1, cb = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &cb) != ERROR_SUCCESS)
        return false;
    return light == 0;
}

static void paletteBuild(Palette& p) {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0);
    p.highContrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    // Тема: по умолчанию как в системе; пункт меню «Вид → Тема» переопределяет.
    const int mode = g_themeMode;
    p.dark = !p.highContrast && (mode == 2 || (mode == 0 && systemAppsDark()));

    if (p.highContrast) {
        const COLORREF win = GetSysColor(COLOR_WINDOW), wt = GetSysColor(COLOR_WINDOWTEXT);
        const COLORREF hl = GetSysColor(COLOR_HIGHLIGHT), hlt = GetSysColor(COLOR_HIGHLIGHTTEXT);
        const COLORREF gray = GetSysColor(COLOR_GRAYTEXT), face = GetSysColor(COLOR_BTNFACE);
        p.chrome = win; p.surface = win; p.surfaceAlt = win;
        p.stroke = p.divider = p.separator = p.controlStroke = p.controlStrokeStrong = wt;
        p.text = p.textMuted = p.textStale = wt;
        p.textTertiary = p.textDisabled = gray;
        p.textOnAccent = hlt;
        p.hover = p.pressed = p.tabHover = hl;
        p.rowHover = win;
        p.accent = p.accentHover = p.accentPressed = hl;
        p.accentSoft = win;
        p.sel = p.selHover = hl;
        p.selInactive = face;
        p.focus = wt;
        p.ok = p.warn = p.err = p.exc = wt;
        p.okBg = p.warnBg = p.errBg = p.excBg = win;
        p.stopped = gray;
        p.tx = p.rx = wt;
        p.txRowBg = win;
        p.flash = win;
        p.iconInk = GetSysColor(COLOR_BTNTEXT);
    } else if (p.dark) {
        p.chrome = RGB(0x20,0x20,0x20); p.surface = RGB(0x2B,0x2B,0x2B); p.surfaceAlt = RGB(0x30,0x30,0x30);
        p.stroke = RGB(0x1C,0x1C,0x1C); p.divider = RGB(0x3D,0x3D,0x3D); p.separator = RGB(0x3D,0x3D,0x3D);
        p.controlStroke = RGB(0x45,0x45,0x45); p.controlStrokeStrong = RGB(0x9B,0x9B,0x9B);
        p.text = RGB(0xFF,0xFF,0xFF); p.textMuted = RGB(0xCF,0xCF,0xCF); p.textTertiary = RGB(0x9B,0x9B,0x9B);
        p.textDisabled = RGB(0x78,0x78,0x78); p.textStale = RGB(0x9E,0x9E,0x9E); p.textOnAccent = RGB(0x00,0x00,0x00);
        p.hover = RGB(0x2D,0x2D,0x2D); p.pressed = RGB(0x29,0x29,0x29); p.rowHover = RGB(0x35,0x35,0x35); p.tabHover = RGB(0x33,0x33,0x33);
        p.accent = RGB(0x60,0xCD,0xFF); p.accentHover = RGB(0x5A,0xBC,0xE9); p.accentPressed = RGB(0x53,0xAA,0xD2); p.accentSoft = RGB(0x31,0x3E,0x44);
        p.sel = RGB(0x35,0x48,0x51); p.selHover = RGB(0x38,0x52,0x5E); p.selInactive = RGB(0x42,0x42,0x42); p.focus = RGB(0xFF,0xFF,0xFF);
        p.ok = RGB(0x6C,0xCB,0x5F); p.okBg = RGB(0x39,0x3D,0x1B); p.warn = RGB(0xFC,0xE1,0x00); p.warnBg = RGB(0x43,0x35,0x19);
        p.err = RGB(0xFF,0x99,0xA4); p.errBg = RGB(0x44,0x27,0x26); p.exc = RGB(0xFF,0xB2,0x7A); p.excBg = RGB(0x3E,0x2A,0x1C);
        p.stopped = RGB(0x9B,0x9B,0x9B);
        p.tx = RGB(0x60,0xCD,0xFF); p.txRowBg = RGB(0x2E,0x35,0x38); p.rx = RGB(0x4F,0xCF,0xCF); p.flash = RGB(0x43,0x35,0x19);
        p.iconInk = RGB(0xD6,0xD6,0xD6);
    } else {
        p.chrome = RGB(0xF3,0xF3,0xF3); p.surface = RGB(0xFF,0xFF,0xFF); p.surfaceAlt = RGB(0xF9,0xF9,0xF9);
        p.stroke = RGB(0xE5,0xE5,0xE5); p.divider = RGB(0xEB,0xEB,0xEB); p.separator = RGB(0xD6,0xD6,0xD6);
        p.controlStroke = RGB(0xD1,0xD1,0xD1); p.controlStrokeStrong = RGB(0x8A,0x8A,0x8A);
        p.text = RGB(0x1B,0x1B,0x1B); p.textMuted = RGB(0x61,0x61,0x61); p.textTertiary = RGB(0x8A,0x8A,0x8A);
        p.textDisabled = RGB(0xA3,0xA3,0xA3); p.textStale = RGB(0x76,0x76,0x76); p.textOnAccent = RGB(0xFF,0xFF,0xFF);
        p.hover = RGB(0xEA,0xEA,0xEA); p.pressed = RGB(0xED,0xED,0xED); p.rowHover = RGB(0xF2,0xF2,0xF2); p.tabHover = RGB(0xF5,0xF5,0xF5);
        p.accent = RGB(0x00,0x5F,0xB8); p.accentHover = RGB(0x1A,0x6F,0xBF); p.accentPressed = RGB(0x33,0x7F,0xC6); p.accentSoft = RGB(0xE6,0xEF,0xF8);
        p.sel = RGB(0xD6,0xE5,0xF4); p.selHover = RGB(0xC7,0xDC,0xEF); p.selInactive = RGB(0xE3,0xE3,0xE3); p.focus = RGB(0x1B,0x1B,0x1B);
        p.ok = RGB(0x0F,0x7B,0x0F); p.okBg = RGB(0xDF,0xF6,0xDD); p.warn = RGB(0x9D,0x5D,0x00); p.warnBg = RGB(0xFF,0xF4,0xCE);
        p.err = RGB(0xC4,0x2B,0x1C); p.errBg = RGB(0xFD,0xE7,0xE9); p.exc = RGB(0xA6,0x4B,0x00); p.excBg = RGB(0xFC,0xED,0xE0);
        p.stopped = RGB(0x8A,0x8A,0x8A);
        p.tx = RGB(0x00,0x5F,0xB8); p.txRowBg = RGB(0xF2,0xF7,0xFB); p.rx = RGB(0x03,0x78,0x7C); p.flash = RGB(0xFF,0xF4,0xCE);
        p.iconInk = RGB(0x42,0x42,0x42);
    }
    p.strokeSoft = p.divider;
    p.altRow     = p.surfaceAlt;
}

const Palette& palette() {
    if (!g_paletteInit) { paletteBuild(g_palette); g_paletteInit = true; }
    return g_palette;
}

void paletteRebuild() {
    paletteBuild(g_palette);
    g_paletteInit = true;
}

void themeExplorer(HWND h) {
    if (!h) return;
    // Имя подтемы «DarkMode_Explorer» не задокументировано: на системах без неё
    // вызов просто ничего не меняет (Windows 10 1809+ и 11 его знают).
    const bool dark = palette().dark;
    SetWindowTheme(h, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
}

// ----------------------------------------------------- Без анимаций темы ----
// Списки, деревья, кнопки, комбобоксы и панель инструментов с темой плавно
// гасят подсветку наведения и выделения (анимация buffered paint). Пока она
// идёт, WM_PAINT элемента рисует кадры анимации — снимки, сделанные при её
// начале, — а не текущее содержимое, и всё, что объявили недействительным за
// это время, считается нарисованным. Отсюда «таблица показывает прежний блок,
// пока не наведёшь мышь»: переключились на другой узел, пока у строки гасла
// подсветка, — и на экране остались строки прежнего блока; кнопка панели,
// которую в это время выключили, осталась яркой. Наведение и выделение мы
// рисуем сами и сразу, анимации не нужны.
//
// Анимацию запускает сам элемент в ответ на мышь, клавиатуру и фокус — сразу
// после такого сообщения её и гасим, до первого кадра. На случай, если она всё
// же успела начаться, при отрисовке вскоре после ввода тоже гасим и рисуем окно
// целиком: кадр, на котором её остановили, не должен остаться на экране. Вне
// этого окна времени анимаций нет, и отрисовка идёт как обычно — только то,
// что объявлено недействительным (таблица на тике 5 Гц не перерисовывается
// целиком без нужды).
static const DWORD kFadeWindowMs = 1500;

static void fadeStop(HWND h) {
    static const bool ready = SUCCEEDED(BufferedPaintInit());
    if (ready) BufferedPaintStopAllAnimations(h);
}

static bool fadeInputMsg(UINT m) {
    switch (m) {
    case WM_MOUSEMOVE:   case WM_MOUSELEAVE:  case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP:   case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP:   case WM_CAPTURECHANGED:
    case WM_KEYDOWN:     case WM_KEYUP:       case WM_SETFOCUS:   case WM_KILLFOCUS:
    case WM_ENABLE:
        return true;
    default:
        return false;
    }
}

// До обработки сообщения элементом. wp != 0 у WM_PAINT — рисование в чужой DC
// (печать окна), его не трогаем.
static void fadeBefore(HWND h, UINT m, WPARAM w, DWORD lastInput) {
    if (m != WM_PAINT || w) return;
    if (GetTickCount() - lastInput >= kFadeWindowMs) return;
    fadeStop(h);
    InvalidateRect(h, nullptr, FALSE);
}

// После обработки (окно к этому времени могло закрыться — проверяет вызывающий).
static void fadeAfter(HWND h, UINT m, DWORD& lastInput) {
    if (!fadeInputMsg(m)) return;
    lastInput = GetTickCount();
    fadeStop(h);
}

struct FadeState { DWORD lastInput = 0; };

static LRESULT CALLBACK noFadeProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    auto* fs = reinterpret_cast<FadeState*>(ref);
    if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(h, noFadeProc, 1);
        delete fs;
        return DefSubclassProc(h, m, w, l);
    }
    fadeBefore(h, m, w, fs->lastInput);
    const LRESULT r = DefSubclassProc(h, m, w, l);
    if (IsWindow(h)) fadeAfter(h, m, fs->lastInput);   // щелчок мог закрыть диалог
    return r;
}

void noFadeInstall(HWND h) {
    if (!h) return;
    DWORD_PTR old = 0;
    if (GetWindowSubclass(h, noFadeProc, 1, &old)) return;   // уже стоит
    SetWindowSubclass(h, noFadeProc, 1, DWORD_PTR(new FadeState));
}

// ----------------------------------------------------- Рисование: помощники --
void fillRect(HDC dc, const RECT& rc, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// Сглаженный скруглённый прямоугольник: покрытие пикселя считается по
// расстоянию до края, рисуется 32-bpp DIB с домноженной альфой через
// AlphaBlend. GDI сам фигуры не сглаживает, а «ступеньки» на радиусах 4–8 px
// видны. Для больших прямоугольников тяжеловато — зовётся только для кнопок,
// вкладок, пилюль и точек.
void aaRoundRect(HDC dc, const RECT& rc, float radius, COLORREF fill, COLORREF stroke,
                 float strokeW) {
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); DeleteDC(mem); return; }
    HGDIOBJ old = SelectObject(mem, bmp);
    auto* px = static_cast<BYTE*>(bits);
    const float r = std::min(radius, std::min(w, h) / 2.0f);
    const bool hasStroke = (stroke != CLR_NONE) && strokeW > 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Расстояние от центра пикселя до внутренности скруглённого прямоугольника.
            const float cx = x + 0.5f, cy = y + 0.5f;
            const float dx = std::max(std::max(r - cx, cx - (w - r)), 0.0f);
            const float dy = std::max(std::max(r - cy, cy - (h - r)), 0.0f);
            const float dEdge = r - std::sqrt(dx * dx + dy * dy);   // >0 внутри, <0 снаружи
            float cov = std::min(1.0f, std::max(0.0f, dEdge + 0.5f));
            COLORREF c = fill;
            if (hasStroke) {
                const float inner = std::min(1.0f, std::max(0.0f, dEdge - strokeW + 0.5f));
                // Снаружи — ничего, в кольце — обводка, внутри — заливка.
                if (fill == CLR_NONE) { cov = cov - inner; c = stroke; }
                else if (inner < 1.0f) c = stroke;
            } else if (fill == CLR_NONE) cov = 0;
            const int a = int(cov * 255 + 0.5f);
            BYTE* p = px + (size_t(y) * size_t(w) + size_t(x)) * 4;
            p[0] = BYTE(GetBValue(c) * a / 255);
            p[1] = BYTE(GetGValue(c) * a / 255);
            p[2] = BYTE(GetRValue(c) * a / 255);
            p[3] = BYTE(a);
        }
    }
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    AlphaBlend(dc, rc.left, rc.top, w, h, mem, 0, 0, w, h, bf);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void statusDot(HDC dc, int cx, int cy, int d, COLORREF c, bool ring, COLORREF bg) {
    RECT r = {cx - d / 2, cy - d / 2, cx - d / 2 + d, cy - d / 2 + d};
    if (ring) aaRoundRect(dc, r, d / 2.0f, CLR_NONE, c, 1.5f);
    else      aaRoundRect(dc, r, d / 2.0f, c);
    (void)bg;
}

void applyWindowChrome(HWND h) {
    static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    using SetAttr = HRESULT (WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static auto set = reinterpret_cast<SetAttr>(GetProcAddress(dwm, "DwmSetWindowAttribute"));
    if (!set) return;
    // Номера из dwmapi.h (DWMWINDOWATTRIBUTE) — заголовок может быть старым.
    const DWORD kImmersiveDarkMode = 20, kCornerPreference = 33, kCaptionColor = 35,
                kTextColor = 36;
    const Palette& p = palette();
    const BOOL dark = p.dark ? TRUE : FALSE;
    set(h, kImmersiveDarkMode, &dark, sizeof(dark));
    const int roundCorners = 2;                       // DWMWCP_ROUND
    set(h, kCornerPreference, &roundCorners, sizeof(roundCorners));
    // Заголовок сливается с панелью инструментов в обеих темах, как у
    // «Блокнота» Windows 11. При высокой контрастности — системные цвета.
    if (p.highContrast) {
        const COLORREF def = COLORREF(0xFFFFFFFF);     // DWMWA_COLOR_DEFAULT
        set(h, kCaptionColor, &def, sizeof(def));
        set(h, kTextColor, &def, sizeof(def));
    } else {
        set(h, kCaptionColor, &p.chrome, sizeof(p.chrome));
        set(h, kTextColor, &p.text, sizeof(p.text));
    }
}

// ============================================================== Значки =======
// Полосы значков лежат в ресурсах как сырые BGRA (см. tools/make_icons.py):
// никакого декодера, пиксели сразу отдаются ImageList. Полосы две — обычная и
// вдвое крупнее; какую брать, решает масштаб экрана.
// Ключевые цвета полосы (светлые токены из tools/make_icons_v2.py): по ним
// пиксели перекрашиваются под тему и состояние. В светлой теме перекраска
// тождественна.
static void recolorStrip(BYTE* px, size_t pixels, IconTone tone, const Palette& pal) {
    static const COLORREF kKeys[5] = {RGB(0x42,0x42,0x42), RGB(0x00,0x5F,0xB8),
                                      RGB(0x0F,0x7B,0x0F), RGB(0xC4,0x2B,0x1C), RGB(0x9D,0x5D,0x00)};
    const COLORREF map[5] = {pal.iconInk, pal.accent, pal.ok, pal.err, pal.warn};
    for (size_t i = 0; i < pixels; ++i, px += 4) {
        const int a = px[3];
        if (!a) continue;
        COLORREF c;
        if (pal.highContrast)           c = GetSysColor(COLOR_BTNTEXT);
        else if (tone == ICON_DISABLED) c = pal.textDisabled;
        else if (tone == ICON_ON_ACCENT) c = pal.textOnAccent;
        else {
            const int b = px[0] * 255 / a, g = px[1] * 255 / a, r = px[2] * 255 / a;
            int best = 0, bestD = INT_MAX;
            for (int k = 0; k < 5; ++k) {
                const int dr = r - GetRValue(kKeys[k]), dg = g - GetGValue(kKeys[k]),
                          db = b - GetBValue(kKeys[k]);
                const int d = dr * dr + dg * dg + db * db;
                if (d < bestD) { bestD = d; best = k; }
            }
            c = map[best];
        }
        px[0] = BYTE(GetBValue(c) * a / 255);
        px[1] = BYTE(GetGValue(c) * a / 255);
        px[2] = BYTE(GetRValue(c) * a / 255);
    }
}

HIMAGELIST loadIconStrip(int resSmall, int resLarge, int pxSmall, int pxLarge, IconTone tone) {
    const bool large = (g_dpi >= 144);
    const int res = large ? resLarge : resSmall;
    const int px = large ? pxLarge : pxSmall;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    HRSRC h = FindResourceW(inst, MAKEINTRESOURCEW(res), RT_RCDATA);
    if (!h) return nullptr;
    HGLOBAL g = LoadResource(inst, h);
    if (!g) return nullptr;
    const void* data = LockResource(g);
    const DWORD bytes = SizeofResource(inst, h);
    if (!data || !bytes) return nullptr;

    const int count = int(bytes / DWORD(px * px * 4));
    if (count <= 0) return nullptr;
    const int width = px * count;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -px;         // сверху вниз, как лежит в ресурсе
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* pixels = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!bmp || !pixels) { if (bmp) DeleteObject(bmp); return nullptr; }
    std::memcpy(pixels, data, size_t(width) * size_t(px) * 4);
    recolorStrip(static_cast<BYTE*>(pixels), size_t(width) * size_t(px), tone, palette());

    HIMAGELIST il = ImageList_Create(px, px, ILC_COLOR32 | ILC_MASK, count, 0);
    if (il) ImageList_Add(il, bmp, nullptr);
    DeleteObject(bmp);
    return il;
}

// ========================================================== Строка меню ======
// Строка меню — фон оболочки, пункты 28 px с подложкой наведения радиус 4
// (design-spec-v2 §4.2). Выпадающие меню остаются системными. Верхние пункты —
// MFT_OWNERDRAW: только так меню узнаёт тёмную тему; текст пунктов держим у
// себя, в dwItemData — номер пункта.
static std::vector<std::wstring> g_menuTitles;
static HBRUSH g_menuBrush = nullptr;

void menuThemeApply(HWND h) {
    HMENU menu = GetMenu(h);
    if (!menu) return;
    const Palette& p = palette();
    HBRUSH old = g_menuBrush;
    g_menuBrush = CreateSolidBrush(p.chrome);
    MENUINFO mi{};
    mi.cbSize = sizeof(mi);
    mi.fMask = MIM_BACKGROUND;
    mi.hbrBack = g_menuBrush;
    SetMenuInfo(menu, &mi);
    if (old) DeleteObject(old);

    const int n = GetMenuItemCount(menu);
    if (g_menuTitles.empty()) {
        for (int i = 0; i < n; ++i) {
            wchar_t text[128] = {0};
            GetMenuStringW(menu, UINT(i), text, 127, MF_BYPOSITION);
            g_menuTitles.push_back(text);
        }
    }
    for (int i = 0; i < n && size_t(i) < g_menuTitles.size(); ++i) {
        MENUITEMINFOW ii{};
        ii.cbSize = sizeof(ii);
        ii.fMask = MIIM_FTYPE | MIIM_DATA;
        GetMenuItemInfoW(menu, UINT(i), TRUE, &ii);
        ii.fMask = MIIM_FTYPE | MIIM_DATA;
        ii.fType |= MFT_OWNERDRAW;
        ii.dwItemData = ULONG_PTR(i);
        SetMenuItemInfoW(menu, UINT(i), TRUE, &ii);
    }
    DrawMenuBar(h);
}

bool menuThemeMeasure(MEASUREITEMSTRUCT* mi) {
    if (mi->CtlType != ODT_MENU || mi->itemData >= g_menuTitles.size()) return false;
    HDC dc = GetDC(nullptr);
    HGDIOBJ oldFont = SelectObject(dc, uiFont());
    const std::wstring& t = g_menuTitles[mi->itemData];
    RECT r = {0, 0, 0, 0};
    DrawTextW(dc, t.c_str(), -1, &r, DT_SINGLELINE | DT_CALCRECT);
    SelectObject(dc, oldFont);
    ReleaseDC(nullptr, dc);
    mi->itemWidth  = UINT(r.right + dpiScale(20)) - dpiScale(6);   // система добавляет свои поля
    mi->itemHeight = UINT(dpiScale(28));
    return true;
}

bool menuThemeDraw(DRAWITEMSTRUCT* di) {
    if (di->CtlType != ODT_MENU || di->itemData >= g_menuTitles.size()) return false;
    const Palette& p = palette();
    HDC dc = di->hDC;
    RECT rc = di->rcItem;
    fillRect(dc, rc, p.chrome);
    const bool hot = (di->itemState & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
    if (hot) {
        RECT bg = {rc.left, rc.top + dpiScale(2), rc.right, rc.bottom - dpiScale(2)};
        aaRoundRect(dc, bg, float(dpiScale(4)), p.hover);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, (di->itemState & ODS_INACTIVE) ? p.textMuted : p.text);
    HGDIOBJ oldFont = SelectObject(dc, uiFont());
    UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_CENTER;
    if (di->itemState & ODS_NOACCEL) fmt |= DT_HIDEPREFIX;
    DrawTextW(dc, g_menuTitles[di->itemData].c_str(), -1, &rc, fmt);
    SelectObject(dc, oldFont);
    return true;
}

// В тёмной теме система рисует под строкой меню светлую линию 1 px —
// закрашиваем её после DefWindowProc.
void menuThemeFixNc(HWND h) {
    const Palette& p = palette();
    if (!p.dark) return;
    MENUBARINFO mbi{};
    mbi.cbSize = sizeof(mbi);
    if (!GetMenuBarInfo(h, OBJID_MENU, 0, &mbi)) return;
    RECT win{};
    GetWindowRect(h, &win);
    RECT line = {mbi.rcBar.left - win.left, mbi.rcBar.bottom - win.top,
                 mbi.rcBar.right - win.left, mbi.rcBar.bottom - win.top + 1};
    HDC dc = GetWindowDC(h);
    if (dc) { fillRect(dc, line, p.chrome); ReleaseDC(h, dc); }
}

// ============================================================ Диалоги =======
// Диалоги следуют теме без правки каждого из сорока DlgProc: хук WH_CBT ловит
// создание окон класса «#32770» и подклассовывает их. Подкласс красит фон и
// статический текст в цвета палитры, поля ввода и списки — в surface, а
// дочерним элементам даёт тему «DarkMode_Explorer» (имя не задокументировано;
// на системах без неё вызов безвреден). При высокой контрастности — ничего.
static HHOOK  g_dlgHook = nullptr;
static HBRUSH g_dlgChromeBrush = nullptr, g_dlgSurfaceBrush = nullptr;

static HBRUSH dlgBrush(HBRUSH& b, COLORREF c) {
    if (b) {
        LOGBRUSH lb{};
        GetObjectW(b, sizeof(lb), &lb);
        if (lb.lbColor == c) return b;
        DeleteObject(b);
    }
    b = CreateSolidBrush(c);
    return b;
}

// Рамка группы (BS_GROUPBOX) — своя: только линии и подпись. Стандартная рамка
// с темой «прозрачна» и при отрисовке просит родителя закрасить фон под всем
// своим прямоугольником, а соседей внутри себя не отсекает. Когда она
// перерисовывается одна — сменилась подпись (тип канала), её выключили, —
// поля и кнопки внутри неё закрашиваются фоном и не видны, пока не наведёшь
// мышь. Ещё она красит подпись цветом темы, а не нашим (в тёмной теме — тёмным
// по тёмному), и при смене подписи на более короткую оставляет хвост прежней.
static bool isGroupBox(HWND h) {
    wchar_t cls[16] = {0};
    GetClassNameW(h, cls, 15);
    return lstrcmpiW(cls, L"Button") == 0 &&
           (GetWindowLongPtrW(h, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX;
}

static void paintGroupBox(HWND h, HDC dc) {
    const Palette& p = palette();
    RECT rc;
    GetClientRect(h, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    const int saved = SaveDC(dc);
    // Элементы внутри рамки не трогаем вовсе: вырезаем их из области рисования.
    RECT me;
    GetWindowRect(h, &me);
    for (HWND s = GetWindow(h, GW_HWNDFIRST); s; s = GetWindow(s, GW_HWNDNEXT)) {
        if (s == h || !IsWindowVisible(s) || isGroupBox(s)) continue;
        RECT sr, x;
        GetWindowRect(s, &sr);
        if (!IntersectRect(&x, &sr, &me)) continue;
        MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&x), 2);
        ExcludeClipRect(dc, x.left, x.top, x.right, x.bottom);
    }
    HFONT f = reinterpret_cast<HFONT>(SendMessageW(h, WM_GETFONT, 0, 0));
    HGDIOBJ of = SelectObject(dc, f ? f : uiFont());
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const int th = tm.tmHeight;
    wchar_t text[256] = {0};
    GetWindowTextW(h, text, 255);
    const UINT pf = (SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0;

    // Полоса подписи — фоном диалога: так исчезает хвост прежней подписи.
    fillRect(dc, RECT{0, 0, rc.right, std::min<LONG>(th, rc.bottom)}, p.chrome);
    const int y = std::min<LONG>(th / 2, rc.bottom - 1);
    const COLORREF line = p.controlStroke;     // stroke в тёмной теме темнее фона
    fillRect(dc, RECT{0, y, 1, rc.bottom}, line);
    fillRect(dc, RECT{rc.right - 1, y, rc.right, rc.bottom}, line);
    fillRect(dc, RECT{0, rc.bottom - 1, rc.right, rc.bottom}, line);

    const int tx = dpiScale(9), gap = dpiScale(3);
    RECT tr = {tx, 0, std::max<LONG>(tx, rc.right - tx), th};
    int textR = tx - gap;                       // без подписи — линия целиком
    if (text[0]) {
        RECT m = tr;
        DrawTextW(dc, text, -1, &m, DT_SINGLELINE | DT_CALCRECT | pf);
        textR = std::min<LONG>(m.right, tr.right);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, IsWindowEnabled(h) ? p.text : p.textDisabled);
        DrawTextW(dc, text, -1, &tr, DT_SINGLELINE | DT_LEFT | DT_TOP | DT_END_ELLIPSIS | pf);
    }
    if (text[0]) {
        fillRect(dc, RECT{0, y, std::max(0, tx - gap), y + 1}, line);
        fillRect(dc, RECT{std::min<LONG>(textR + gap, rc.right), y, rc.right, y + 1}, line);
    } else {
        fillRect(dc, RECT{0, y, rc.right, y + 1}, line);
    }
    SelectObject(dc, of);
    RestoreDC(dc, saved);
}

static LRESULT CALLBACK groupProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(h, groupProc, 1);
        return DefSubclassProc(h, m, w, l);
    }
    if (palette().highContrast) return DefSubclassProc(h, m, w, l);   // системная рамка
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        if (w) { paintGroupBox(h, HDC(w)); return 0; }
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintGroupBox(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paintGroupBox(h, HDC(w));
        return 0;
    // Сама кнопка на эти сообщения рисует себя сразу, мимо WM_PAINT, — со всей
    // заливкой. Состояние меняем без неё и просим обычную перерисовку.
    case WM_SETTEXT: {
        const LRESULT r = DefWindowProcW(h, m, w, l);
        InvalidateRect(h, nullptr, FALSE);
        return r;
    }
    case WM_ENABLE:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_UPDATEUISTATE: {
        const LRESULT r = DefWindowProcW(h, m, w, l);
        InvalidateRect(h, nullptr, FALSE);
        return r;
    }
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

static BOOL CALLBACK dlgThemeChild(HWND child, LPARAM) {
    wchar_t cls[64] = {0};
    GetClassNameW(child, cls, 63);
    const bool dark = palette().dark;
    if (isGroupBox(child)) {
        SetWindowSubclass(child, groupProc, 1, 0);
        InvalidateRect(child, nullptr, FALSE);
        return TRUE;
    }
    if (lstrcmpiW(cls, L"ComboBox") == 0)
        SetWindowTheme(child, dark ? L"DarkMode_CFD" : L"CFD", nullptr);
    else if (lstrcmpiW(cls, L"Button") == 0 || lstrcmpiW(cls, L"Edit") == 0 ||
             lstrcmpiW(cls, L"ListBox") == 0 || lstrcmpiW(cls, WC_LISTVIEWW) == 0 ||
             lstrcmpiW(cls, WC_TREEVIEWW) == 0 || lstrcmpiW(cls, L"ScrollBar") == 0 ||
             lstrcmpiW(cls, UPDOWN_CLASSW) == 0)
        SetWindowTheme(child, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    if (lstrcmpiW(cls, L"Button") == 0 || lstrcmpiW(cls, L"ComboBox") == 0 ||
        lstrcmpiW(cls, WC_LISTVIEWW) == 0 || lstrcmpiW(cls, WC_TREEVIEWW) == 0)
        noFadeInstall(child);
    return TRUE;
}

static LRESULT CALLBACK dlgThemeProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    const Palette& p = palette();
    switch (m) {
    case WM_INITDIALOG: {
        const LRESULT r = DefSubclassProc(h, m, w, l);
        if (!p.highContrast) {
            applyWindowChrome(h);
            EnumChildWindows(h, dlgThemeChild, 0);
        }
        return r;
    }
    case WM_CTLCOLORDLG:
        if (p.highContrast) break;
        return LRESULT(dlgBrush(g_dlgChromeBrush, p.chrome));
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        if (p.highContrast) break;
        HDC dc = HDC(w);
        SetTextColor(dc, IsWindowEnabled(HWND(l)) ? p.text : p.textDisabled);
        SetBkColor(dc, p.chrome);
        return LRESULT(dlgBrush(g_dlgChromeBrush, p.chrome));
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        if (p.highContrast) break;
        HDC dc = HDC(w);
        SetTextColor(dc, p.text);
        SetBkColor(dc, p.surface);
        return LRESULT(dlgBrush(g_dlgSurfaceBrush, p.surface));
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, dlgThemeProc, 1);
        break;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

static LRESULT CALLBACK dlgCbtHook(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_CREATEWND) {
        // Только диалоги из ресурсов программы. Окно сообщения и выбор файла —
        // тоже #32770, но рисуют себя сами (белая верхняя часть у MessageBox,
        // DirectUI у выбора файла): наш фон под подписями выходил там серыми
        // пятнами, а в тёмной теме — тёмными заплатками на светлом окне.
        const auto* cw = reinterpret_cast<const CBT_CREATEWNDW*>(l);
        HWND h = HWND(w);
        wchar_t cls[32] = {0};
        GetClassNameW(h, cls, 31);
        if (lstrcmpW(cls, L"#32770") == 0 && cw && cw->lpcs &&
            cw->lpcs->hInstance == GetModuleHandleW(nullptr))
            SetWindowSubclass(h, dlgThemeProc, 1, 0);
    }
    return CallNextHookEx(g_dlgHook, code, w, l);
}

void dialogThemeInstall() {
    g_dlgHook = SetWindowsHookExW(WH_CBT, dlgCbtHook, nullptr, GetCurrentThreadId());
}


// =========================================================== Списки =========
// Кисть цвета карточки для WM_CTLCOLOR*: там нужна живая кисть, а не DC_BRUSH.
// Пересоздаётся сама, когда цвет карточки сменился (смена темы).
static HBRUSH   g_surfaceBrush = nullptr;
static COLORREF g_surfaceBrushColor = CLR_NONE;

HBRUSH themeSurfaceBrush() {
    const COLORREF c = palette().surface;
    if (!g_surfaceBrush || g_surfaceBrushColor != c) {
        if (g_surfaceBrush) DeleteObject(g_surfaceBrush);
        g_surfaceBrush = CreateSolidBrush(c);
        g_surfaceBrushColor = c;
    }
    return g_surfaceBrush;
}

// Смесь цветов: t = 0 — a, t = 1 — b (затухание свежей записи).
COLORREF mixColor(COLORREF a, COLORREF b, float t) {
    auto ch = [t](int x, int y) { return BYTE(x + (y - x) * t + 0.5f); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)),
               ch(GetBValue(a), GetBValue(b)));
}

// Рамка толщиной t внутрь прямоугольника.
void frameRect(HDC dc, const RECT& r, COLORREF c, int t) {
    RECT s = {r.left, r.top, r.right, r.top + t};          fillRect(dc, s, c);
    s = {r.left, r.bottom - t, r.right, r.bottom};          fillRect(dc, s, c);
    s = {r.left, r.top + t, r.left + t, r.bottom - t};      fillRect(dc, s, c);
    s = {r.right - t, r.top + t, r.right, r.bottom - t};    fillRect(dc, s, c);
}

// Высота строки ListView (§5.5): в LVSIL_SMALL — список значков шириной 1 и
// нужной высоты; строка отчёта не бывает ниже значка. Сколько система
// добавляет сверху (Windows и Wine считают по-разному), меряем на пробной
// строке и вычитаем.
void listSetRowHeight(HWND lv, int h) {
    auto apply = [lv](int ih) {
        HIMAGELIST il = ImageList_Create(1, ih, ILC_COLOR32, 1, 0);
        HIMAGELIST old = ListView_SetImageList(lv, il, LVSIL_SMALL);
        if (old && old != il) ImageList_Destroy(old);
    };
    apply(h);
    const bool od = (GetWindowLongPtrW(lv, GWL_STYLE) & LVS_OWNERDATA) != 0;
    const bool dummy = ListView_GetItemCount(lv) == 0;
    if (dummy) {
        if (od) {
            ListView_SetItemCountEx(lv, 1, LVSICF_NOINVALIDATEALL);
        } else {
            LVITEMW it{};
            it.mask = LVIF_TEXT;
            it.pszText = const_cast<wchar_t*>(L"");
            ListView_InsertItem(lv, &it);
        }
    }
    RECT r{};
    const bool ok = ListView_GetItemRect(lv, 0, &r, LVIR_BOUNDS) != FALSE;
    if (dummy) {
        if (od) ListView_SetItemCountEx(lv, 0, LVSICF_NOINVALIDATEALL);
        else    ListView_DeleteAllItems(lv);
    }
    const int got = ok ? int(r.bottom - r.top) : h;
    if (got > 0 && got != h && h - (got - h) > 0) apply(h - (got - h));
}

// Состояние одного списка: строка под курсором и минимальная ширина
// последней колонки (она тянется до края, но не уже исходной).

// Последняя колонка — до правого края (§4.6): пустой «хвост» шапки и лишняя
// горизонтальная прокрутка исчезают.
void listFitLastColumn(HWND lv, ListLook* lk) {
    if (!lv || !lk || lk->fitting) return;
    HWND hdr = ListView_GetHeader(lv);
    const int n = hdr ? Header_GetItemCount(hdr) : 0;
    if (n <= 0) return;
    RECT rc;
    GetClientRect(lv, &rc);
    int used = 0;
    for (int c = 0; c < n - 1; ++c) used += ListView_GetColumnWidth(lv, c);
    int w = int(rc.right) - used;
    if (w < lk->lastMinW) w = lk->lastMinW;
    if (w == ListView_GetColumnWidth(lv, n - 1)) return;
    lk->fitting = true;
    ListView_SetColumnWidth(lv, n - 1, w);
    lk->fitting = false;
}

// Строка под точкой (x, y) клиентской области; -1 — нет строки.
static int listRowAt(HWND lv, int y) {
    const int n = ListView_GetItemCount(lv);
    if (n <= 0) return -1;
    const int top = ListView_GetTopIndex(lv);
    RECT r{};
    if (!ListView_GetItemRect(lv, top, &r, LVIR_BOUNDS)) return -1;
    const int hgt = r.bottom - r.top;
    if (hgt <= 0 || y < r.top) return -1;
    const int i = top + (y - r.top) / hgt;
    return i < n ? i : -1;
}

// Перерисовать строку целиком до правого края: рамка фокуса и фон выходят за
// прямоугольник, который список сам объявляет недействительным.
void listInvalidateRow(HWND lv, int i) {
    if (i < 0 || i >= ListView_GetItemCount(lv)) return;
    RECT r{}, cl;
    if (!ListView_GetItemRect(lv, i, &r, LVIR_BOUNDS)) return;
    GetClientRect(lv, &cl);
    r.left = std::min(r.left, cl.left);
    r.right = std::max(r.right, cl.right);
    InvalidateRect(lv, &r, FALSE);
}

void listUpdateHot(HWND lv, ListLook* lk) {
    if (!lv || !lk) return;
    int row = -1;
    if (lk->tracking) {                 // мышь над списком (до WM_MOUSELEAVE)
        POINT pt;
        RECT cl;
        GetCursorPos(&pt);
        ScreenToClient(lv, &pt);
        GetClientRect(lv, &cl);
        if (PtInRect(&cl, pt)) row = listRowAt(lv, pt.y);
    }
    if (row != lk->hot) {
        const int old = lk->hot;
        lk->hot = row;
        listInvalidateRow(lv, old);
        listInvalidateRow(lv, row);
    }
}

// Сабкласс списков: наведение (rowHover), перерисовка выделения при смене
// фокуса и подсказок клавиатуры, последняя колонка до края, цвета поля правки.
static LRESULT listMsg(HWND h, UINT m, WPARAM w, LPARAM l, ListLook* lk) {
    switch (m) {
    // Прокрутка под неподвижной мышью: подсветка должна остаться под курсором,
    // а не уехать вместе со строкой.
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_VSCROLL:
    case WM_HSCROLL: {
        const LRESULT r = DefSubclassProc(h, m, w, l);
        if (IsWindow(h)) listUpdateHot(h, lk);
        return r;
    }
    case WM_MOUSEMOVE: {
        const int row = listRowAt(h, GET_Y_LPARAM(l));
        if (row != lk->hot) {
            const int old = lk->hot;
            lk->hot = row;
            listInvalidateRow(h, old);
            listInvalidateRow(h, row);
        }
        if (!lk->tracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            if (TrackMouseEvent(&tme)) lk->tracking = true;
        }
        break;
    }
    case WM_MOUSELEAVE: {
        lk->tracking = false;
        const int old = lk->hot;
        lk->hot = -1;
        listInvalidateRow(h, old);
        break;
    }
    case WM_KEYDOWN:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        const int before = ListView_GetNextItem(h, -1, LVNI_FOCUSED);
        const LRESULT r = DefSubclassProc(h, m, w, l);
        if (IsWindow(h)) {
            const int after = ListView_GetNextItem(h, -1, LVNI_FOCUSED);
            if (before != after) {
                listInvalidateRow(h, before);
                listInvalidateRow(h, after);
            }
        }
        return r;
    }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_UPDATEUISTATE: {
        // Выделение меняет цвет (sel ↔ selInactive), рамка фокуса — видимость.
        const LRESULT r = DefSubclassProc(h, m, w, l);
        InvalidateRect(h, nullptr, FALSE);
        return r;
    }
    case WM_SIZE: {
        const LRESULT r = DefSubclassProc(h, m, w, l);
        listFitLastColumn(h, lk);
        return r;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm && nm->hwndFrom == ListView_GetHeader(h) &&
            (nm->code == HDN_ITEMCHANGEDW || nm->code == HDN_ITEMCHANGEDA)) {
            const LRESULT r = DefSubclassProc(h, m, w, l);
            listFitLastColumn(h, lk);
            return r;
        }
        break;
    }
    // Поле правки в ячейке — дочернее окно списка: его цвета спрашивают здесь.
    case WM_CTLCOLOREDIT: {
        HDC dc = HDC(w);
        SetTextColor(dc, palette().text);
        SetBkColor(dc, palette().surface);
        return LRESULT(themeSurfaceBrush());
    }
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

// ...и без анимаций темы (см. fadeBefore/fadeAfter).
static LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    auto* lk = reinterpret_cast<ListLook*>(ref);
    if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(h, listProc, 1);
        return DefSubclassProc(h, m, w, l);
    }
    fadeBefore(h, m, w, lk->lastInput);
    const LRESULT r = listMsg(h, m, w, l, lk);
    if (IsWindow(h)) fadeAfter(h, m, lk->lastInput);
    return r;
}

// Шапка колонок (§5.6): 28 px, фон surface, текст textMuted Regular,
// разделители 1×14 divider, внизу линия divider; «хвост» справа — тем же фоном.
static void paintHeader(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ ob = SelectObject(dc, bmp);
    const Palette& p = palette();
    fillRect(dc, rc, p.surface);
    HGDIOBJ of = SelectObject(dc, uiFont());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, p.textMuted);
    const int n = Header_GetItemCount(h);
    const int sepH = dpiScale(14);
    const int sepY = (rc.bottom - sepH) / 2;
    for (int i = 0; i < n; ++i) {
        RECT ir{};
        if (!Header_GetItemRect(h, i, &ir)) continue;
        wchar_t buf[128] = {0};
        HDITEMW it{};
        it.mask = HDI_TEXT | HDI_FORMAT;
        it.pszText = buf;
        it.cchTextMax = 127;
        Header_GetItem(h, i, &it);
        RECT tr = ir;
        tr.left += dpiScale(i == 0 ? 12 : 8);
        tr.right -= dpiScale(8);
        tr.bottom -= 1;
        const UINT al = (it.fmt & HDF_RIGHT) ? DT_RIGHT : (it.fmt & HDF_CENTER) ? DT_CENTER : DT_LEFT;
        DrawTextW(dc, buf, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | al);
        if (i > 0) {
            RECT s = {ir.left, sepY, ir.left + 1, sepY + sepH};
            fillRect(dc, s, p.divider);
        }
    }
    RECT line = {0, rc.bottom - 1, rc.right, rc.bottom};
    fillRect(dc, line, p.divider);
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, of);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

static LRESULT CALLBACK headerProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
    case HDM_LAYOUT: {                        // своя высота шапки
        const LRESULT r = DefSubclassProc(h, m, w, l);
        auto* hl = reinterpret_cast<HDLAYOUT*>(l);
        if (hl && hl->prc && hl->pwpos) {
            const int hh = dpiScale(28);
            hl->prc->top += hh - hl->pwpos->cy;   // строки начинаются под шапкой
            hl->pwpos->cy = hh;
        }
        return r;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintHeader(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paintHeader(h, HDC(w));
        return 0;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, headerProc, 1);
        break;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

// Оформить список: сабклассы, высота строки, цвета фона.
void listDecorate(HWND lv, ListLook* lk, int rowH, bool header) {
    SetWindowSubclass(lv, listProc, 1, DWORD_PTR(lk));
    if (header)
        if (HWND hh = ListView_GetHeader(lv)) SetWindowSubclass(hh, headerProc, 1, 0);
    const Palette& p = palette();
    ListView_SetBkColor(lv, p.surface);
    ListView_SetTextBkColor(lv, p.surface);
    ListView_SetTextColor(lv, p.text);
    listSetRowHeight(lv, rowH);
}


// ==================================================== Строка состояния =====
// Строка «подпись: значение   подпись: значение»: подпись приглушённая,
// значение основным цветом; ненулевые «Ошибок»/«Ошибки» — err, «Исключений» —
// exc, «Нет ответа»/«Нет маршрута»/«Тайм-аутов» — warn. Перед подписью — точка,
// если dot() её просит.
void paintStatusText(HDC dc, const RECT& area, const std::wstring& text, StatusDotFn dotFn) {
    const Palette& p = palette();
    int x = area.left;
    const int cy = (area.top + area.bottom) / 2;
    size_t pos = 0;
    while (pos <= text.size() && x < area.right) {
        size_t next = text.find(L"   ", pos);
        std::wstring frag = text.substr(pos, next == std::wstring::npos ? std::wstring::npos : next - pos);
        pos = (next == std::wstring::npos) ? text.size() + 1 : next + 3;
        while (!frag.empty() && frag.front() == L' ') frag.erase(frag.begin());
        if (frag.empty()) continue;
        std::wstring label = frag, value;
        const size_t colon = frag.rfind(L": ");
        if (colon != std::wstring::npos) { label = frag.substr(0, colon + 2); value = frag.substr(colon + 2); }

        COLORREF dotColor = CLR_NONE;
        bool ring = false;
        if (dotFn && dotFn(label, value, dotColor, ring) && dotColor != CLR_NONE) {
            const int d = dpiScale(8);
            statusDot(dc, x + d / 2, cy, d, dotColor, ring, p.chrome);
            x += d + dpiScale(6);
        }
        COLORREF valueColor = p.text;
        const bool nonzero = !value.empty() && value != L"0";
        if (nonzero) {
            if (label.rfind(L"Ошибок", 0) == 0 || label.rfind(L"Ошибки", 0) == 0) valueColor = p.err;
            else if (label.rfind(L"Исключений", 0) == 0) valueColor = p.exc;
            else if (label.rfind(L"Нет ответа", 0) == 0 || label.rfind(L"Нет маршрута", 0) == 0 ||
                     label.rfind(L"Тайм-аут", 0) == 0) valueColor = p.warn;
        }
        RECT tr = {x, area.top, area.right, area.bottom};
        SIZE sz{};
        SetTextColor(dc, colon == std::wstring::npos ? p.text : p.textMuted);
        DrawTextW(dc, label.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        GetTextExtentPoint32W(dc, label.c_str(), int(label.size()), &sz);
        x += sz.cx;
        if (!value.empty()) {
            RECT vr = {x, area.top, area.right, area.bottom};
            SetTextColor(dc, valueColor);
            DrawTextW(dc, value.c_str(), -1, &vr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
            GetTextExtentPoint32W(dc, value.c_str(), int(value.size()), &sz);
            x += sz.cx;
        }
        x += dpiScale(12);
    }
}

// ================================================== Панель инструментов =====
void drawToolbarButton(HDC dc, const RECT& rc, UINT itemState, HIMAGELIST normal,
                       HIMAGELIST disabledList, HIMAGELIST onAccent, int icon,
                       const wchar_t* text, int padL, int padR, int gap) {
    const Palette& p = palette();
    const bool disabled = (itemState & CDIS_DISABLED) != 0;
    const bool hot      = (itemState & (CDIS_HOT | CDIS_MARKED)) != 0;
    const bool pressed  = (itemState & CDIS_SELECTED) != 0;
    // Кнопка-выключатель во включённом положении — акцентная заливка с текстом
    // и значком на акценте: состояние читается и без курсора.
    const bool checked  = (itemState & CDIS_CHECKED) != 0;

    fillRect(dc, rc, p.chrome);
    if (checked || pressed || hot) {
        COLORREF fill;
        if (checked) fill = pressed ? p.accentPressed : hot ? p.accentHover : p.accent;
        else         fill = pressed ? p.pressed : p.hover;
        RECT bg = {rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1};
        aaRoundRect(dc, bg, float(dpiScale(4)), fill);
    }

    int x = rc.left + padL;
    HIMAGELIST il = disabled ? disabledList : checked ? onAccent : normal;
    if (!il) il = normal;
    if (il && icon >= 0) {
        int iw = 0, ih = 0;
        ImageList_GetIconSize(il, &iw, &ih);
        const int y = rc.top + (rc.bottom - rc.top - ih) / 2;
        ImageList_DrawEx(il, icon, dc, x, y, iw, ih, CLR_NONE, CLR_NONE, ILD_NORMAL);
        x += iw + gap;
    }

    RECT tr = {x, rc.top, rc.right - padR + 2, rc.bottom};
    const int oldMode = SetBkMode(dc, TRANSPARENT);
    const COLORREF col = disabled ? p.textDisabled : checked ? p.textOnAccent
                       : pressed ? p.textMuted : p.text;
    const COLORREF oldCol = SetTextColor(dc, col);
    HGDIOBJ oldFont = SelectObject(dc, uiFont());
    DrawTextW(dc, text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
    SetTextColor(dc, oldCol);
    SetBkMode(dc, oldMode);
}

void drawToolbarSeparators(HWND tb, HDC dc) {
    const Palette& p = palette();
    const int n = int(SendMessageW(tb, TB_BUTTONCOUNT, 0, 0));
    for (int i = 0; i < n; ++i) {
        TBBUTTON b{};
        if (!SendMessageW(tb, TB_GETBUTTON, WPARAM(i), LPARAM(&b))) continue;
        if (!(b.fsStyle & BTNS_SEP)) continue;
        RECT r{};
        SendMessageW(tb, TB_GETITEMRECT, WPARAM(i), LPARAM(&r));
        const int x = (r.left + r.right) / 2;
        const int cy = (r.top + r.bottom) / 2, hh = dpiScale(8);
        RECT line = {x, cy - hh, x + 1, cy + hh};
        fillRect(dc, line, p.separator);
    }
}

}  // namespace ui
