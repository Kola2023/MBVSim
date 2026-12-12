// Оформление MBVSim 3 — общее для MBVSim и MBVGate (шлюз собирается из этих же
// исходников). Палитра v2 по design/design-spec-v2.md: нейтральные серые
// Windows 11, один акцент, светлая и тёмная тема, высокая контрастность.
// Модуль ничего не знает об окнах программы: какая тема выбрана, говорит
// themeSetMode(), когда перерисовать — решает программа.
#pragma once

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <string>

namespace ui {

// ----------------------------------------------------------------- DPI ------
void themeSetDpi(int dpi);
int  themeDpi();
int  dpiScale(int value);

// --------------------------------------------------------------- Шрифты -----
HFONT uiFont();               // Segoe UI 9 pt
HFONT uiFontBold();           // Semibold — заголовки, активные вкладки
HFONT uiFontTitle();          // 14 px Semibold — крупный заголовок
HFONT uiFontTitleRegular();   // 14 px Regular — его вторая, приглушённая часть
HFONT monoFont();             // Cascadia Mono / Consolas — байты, кадры
void  applyFont(HWND h);

// --------------------------------------------------------------- Палитра ----
struct Palette {
    bool dark = false, highContrast = false;
    // Оболочка и поверхности
    COLORREF chrome;        // фон оболочки: меню, панель инструментов, зазоры, строка состояния
    COLORREF surface;       // карточки панелей, фон таблиц, дерева, полей
    COLORREF surfaceAlt;    // чередующиеся строки
    COLORREF stroke;        // рамка карточки, линия над строкой состояния
    COLORREF divider;       // линии внутри карточки: под заголовком, под шапкой колонок
    COLORREF separator;     // вертикальные разделители панели инструментов и статуса
    COLORREF controlStroke, controlStrokeStrong;   // рамки полей и комбобоксов
    // Текст
    COLORREF text, textMuted, textTertiary, textDisabled, textStale, textOnAccent;
    // Взаимодействие
    COLORREF hover, pressed, rowHover, tabHover;
    COLORREF accent, accentHover, accentPressed, accentSoft;
    COLORREF sel, selHover, selInactive, focus;
    // Статусы
    COLORREF ok, okBg, warn, warnBg, err, errBg, exc, excBg, stopped;
    // Таблица и монитор
    COLORREF tx, txRowBg, rx, flash, iconInk;
    // Старые имена — пока весь код не переведён на новые.
    COLORREF strokeSoft;    // = divider
    COLORREF altRow;        // = surfaceAlt
};
const Palette& palette();
// Режим темы: 0 — как в системе, 1 — светлая, 2 — тёмная. Действует после
// paletteRebuild().
void themeSetMode(int mode);
int  themeMode();
// Перечитать системные настройки (тёмная тема, контрастность) и построить
// палитру заново. Перерисовку окон делает программа.
void paletteRebuild();
// Тёмная ли тема приложений выбрана в системе.
bool systemAppsDark();
// Тема «Explorer» (в тёмной теме — «DarkMode_Explorer») для дерева и списков.
void themeExplorer(HWND h);
// Без анимаций перехода темы (затухание наведения и выделения) у дерева,
// панели инструментов, кнопок, комбобоксов: пока такая анимация идёт, элемент
// рисует её кадры вместо текущего содержимого. Списки, оформленные
// listDecorate, и элементы диалогов получают это сами.
void noFadeInstall(HWND h);

// ---------------------------------------------------------------- Значки ----
// Полоса значков из ресурса exe (сырые BGRA) -> ImageList под DPI. Пиксели
// перекрашиваются под тему: ключевые цвета полосы -> токены палитры.
enum IconTone { ICON_THEME, ICON_DISABLED, ICON_ON_ACCENT };
HIMAGELIST loadIconStrip(int resSmall, int resLarge, int pxSmall, int pxLarge,
                         IconTone tone = ICON_THEME);

// -------------------------------------------------------------- Рисование ---
// Заливка прямоугольника цветом без создания кисти.
void fillRect(HDC dc, const RECT& rc, COLORREF c);
// Скруглённый прямоугольник (точка/пилюля — при radius = min(w,h)/2) со
// сглаживанием через AlphaBlend; stroke = CLR_NONE — без обводки.
void aaRoundRect(HDC dc, const RECT& rc, float radius, COLORREF fill,
                 COLORREF stroke = CLR_NONE, float strokeW = 1.0f);
// Точка статуса (d px) или кольцо (ring = true) цветом c, центр (cx, cy).
void statusDot(HDC dc, int cx, int cy, int d, COLORREF c, bool ring, COLORREF bg);

// ------------------------------------------------------ Окно, меню, диалоги -
// Заголовок окна под цвет оболочки и тему, скруглённые углы (DWM).
void applyWindowChrome(HWND h);
// Строка меню окна h: фон оболочки, верхние пункты MFT_OWNERDRAW 28 px.
// В оконной процедуре: WM_MEASUREITEM -> menuThemeMeasure, WM_DRAWITEM ->
// menuThemeDraw, после DefWindowProc в WM_NCPAINT/WM_NCACTIVATE -> menuThemeFixNc.
void menuThemeApply(HWND h);
bool menuThemeMeasure(MEASUREITEMSTRUCT* mi);
bool menuThemeDraw(DRAWITEMSTRUCT* di);
void menuThemeFixNc(HWND h);
// Диалоги программы (#32770 из ресурсов exe; системные — окно сообщения,
// выбор файла — не трогаем) — в цвета палитры; рамки групп рисуются свои.
// Вызвать один раз при старте.
void dialogThemeInstall();

// ------------------------------------------------------------- Списки -------
// Живая кисть цвета карточки для WM_CTLCOLOR* (пересоздаётся при смене темы).
HBRUSH   themeSurfaceBrush();
// Смесь цветов: t = 0 — a, t = 1 — b.
COLORREF mixColor(COLORREF a, COLORREF b, float t);
// Рамка толщиной t внутрь прямоугольника.
void     frameRect(HDC dc, const RECT& r, COLORREF c, int t);

// Состояние одного списка: строка под курсором и минимальная ширина
// последней колонки (она тянется до края, но не уже исходной).
struct ListLook {
    int  hot = -1;
    bool tracking = false;
    int  lastMinW = 0;
    bool fitting = false;
    unsigned long lastInput = 0;    // GetTickCount() последнего ввода (анимации темы)
};
// Высота строки отчёта (ImageList 1×h в LVSIL_SMALL, с поправкой на систему).
void listSetRowHeight(HWND lv, int h);
// Последняя колонка — до правого края, не уже lk->lastMinW.
void listFitLastColumn(HWND lv, ListLook* lk);
// Перерисовать строку целиком до правого края.
void listInvalidateRow(HWND lv, int i);
// Пересчитать строку под курсором: после прокрутки или смены содержимого
// под неподвижной мышью подсветка иначе остаётся на прежнем номере строки.
void listUpdateHot(HWND lv, ListLook* lk);
// Оформить список: наведение, перерисовка выделения при смене фокуса,
// последняя колонка до края, своя шапка 28 px (header = true), высота строки,
// цвета. Строки рисует владелец в NM_CUSTOMDRAW через paintListRow.
void listDecorate(HWND lv, ListLook* lk, int rowH, bool header);

// Вид одной ячейки: текст, цвет, шрифт, выравнивание и точка статуса.
struct CellPaint {
    std::wstring text;
    COLORREF fg = 0;
    HFONT    font = nullptr;
    UINT     align = DT_LEFT;
    COLORREF dot = CLR_NONE;    // точка 8 px перед текстом; CLR_NONE — без неё
    bool     ring = false;      // кольцо вместо точки
    int      padL = -1;         // поле слева; -1 — по умолчанию (12 у первой, 8 у прочих)
};
struct RowPaint {
    COLORREF bg = 0;
    COLORREF frame = CLR_NONE;  // HC: рамка 2 px вместо подсветки свежей записи
};

// Общая отрисовка строки списка (§5.6): фон, выделение sel/selHover/
// selInactive + пилюля accent, наведение rowHover, ячейки слева направо и
// рамка фокуса клавиатуры. cell(c, cp) заполняет вид колонки c.
template <class F>
void paintListRow(HWND lv, HDC dc, int i, const RowPaint& rp, int hot, bool activeExtra,
                         F&& cell) {
    RECT row{};
    if (!ListView_GetItemRect(lv, i, &row, LVIR_BOUNDS)) return;
    RECT cl;
    GetClientRect(lv, &cl);
    RECT full = row;
    if (full.right < cl.right) full.right = cl.right;
    const Palette& p = palette();
    const UINT st = ListView_GetItemState(lv, i, LVIS_SELECTED | LVIS_FOCUSED);
    const bool sel = (st & LVIS_SELECTED) != 0, foc = (st & LVIS_FOCUSED) != 0;
    const bool active = GetFocus() == lv || activeExtra;
    const COLORREF bg = sel ? (active ? (i == hot ? p.selHover : p.sel) : p.selInactive)
                            : (i == hot ? p.rowHover : rp.bg);
    fillRect(dc, full, bg);
    if (!sel && rp.frame != CLR_NONE) frameRect(dc, full, rp.frame, dpiScale(2));
    if (p.highContrast && !sel && i == hot) frameRect(dc, full, p.accent, 1);
    // Выделение цвет текста не меняет; только в высокой контрастности — системный.
    COLORREF forced = CLR_NONE;
    if (p.highContrast && sel) forced = GetSysColor(active ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);

    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, uiFont());
    HWND hdr = ListView_GetHeader(lv);
    int n = hdr ? Header_GetItemCount(hdr) : 1;
    if (n < 1) n = 1;
    const int pad = dpiScale(8), pad0 = dpiScale(12);
    const int cy = (row.top + row.bottom) / 2;
    int x = row.left;
    for (int c = 0; c < n; ++c) {
        const int w = ListView_GetColumnWidth(lv, c);
        RECT cr = {x, row.top, x + w, row.bottom};
        x += w;
        if (w <= 0 || cr.right <= cl.left || cr.left >= cl.right) continue;   // не видна
        CellPaint cp;
        cp.fg = p.text;
        cp.font = uiFont();
        cell(c, cp);
        if (cp.text.empty() && cp.dot == CLR_NONE) continue;
        RECT tr = cr;
        tr.left += cp.padL >= 0 ? cp.padL : (c == 0 ? pad0 : pad);
        tr.right -= pad;
        if (cp.dot != CLR_NONE) {
            const int d = dpiScale(8);
            statusDot(dc, tr.left + d / 2, cy, d, cp.dot, cp.ring, bg);
            tr.left += d + dpiScale(6);
        }
        SelectObject(dc, cp.font);
        SetTextColor(dc, forced != CLR_NONE ? forced : cp.fg);
        DrawTextW(dc, cp.text.c_str(), int(cp.text.size()), &tr,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | cp.align);
    }
    SelectObject(dc, of);
    if (sel) {
        // Пилюля 3 × (высота строки − 12) у левого края — и без фокуса тоже.
        const int ph = std::max(dpiScale(6), int(row.bottom - row.top) - dpiScale(12));
        RECT pill = {row.left + dpiScale(3), cy - ph / 2, row.left + dpiScale(6), cy - ph / 2 + ph};
        aaRoundRect(dc, pill, dpiScale(3) / 2.0f, p.accent);
    }
    if (foc && GetFocus() == lv && !(SendMessageW(lv, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        // Рамка 2 px с радиусом 2: aaRoundRect при толщине ≥ радиуса
        // заливает середину, поэтому — прямоугольник и срезанные углы.
        frameRect(dc, full, p.focus, dpiScale(2));
        SetPixel(dc, full.left, full.top, bg);
        SetPixel(dc, full.right - 1, full.top, bg);
        SetPixel(dc, full.left, full.bottom - 1, bg);
        SetPixel(dc, full.right - 1, full.bottom - 1, bg);
    }
}


// ------------------------------------------------------- Строка состояния --
// Нужна ли точка перед фрагментом «подпись: значение» и какая.
using StatusDotFn = bool (*)(const std::wstring& label, const std::wstring& value,
                             COLORREF& color, bool& ring);
// Фрагменты через три пробела: «Подключено: 2   Ошибок: 0». Подпись
// приглушённая, значение основным цветом (ненулевые ошибки — err и т. п.).
void paintStatusText(HDC dc, const RECT& area, const std::wstring& text,
                     StatusDotFn dot = nullptr);

// ------------------------------------------------------ Панель инструментов -
// Кнопка панели (custom draw, CDDS_ITEMPREPAINT): подложка наведения/нажатия,
// выключатель — акцентная заливка, значок из нужного списка, подпись.
void drawToolbarButton(HDC dc, const RECT& rc, UINT itemState, HIMAGELIST normal,
                       HIMAGELIST disabled, HIMAGELIST onAccent, int icon,
                       const wchar_t* text, int padL, int padR, int gap);
// Разделители панели (custom draw, CDDS_POSTPAINT): линии 1×16.
void drawToolbarSeparators(HWND tb, HDC dc);

}  // namespace ui
