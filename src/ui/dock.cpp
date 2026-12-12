#include "dock.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ui {

static const wchar_t* kClass = L"MBVDockHost";
static const wchar_t* kTabsClass = L"MBVDockTabs";
static const int kSplitter = 8;      // зазор между карточками, он же захват
static const int kMinZone  = 90;

// Геометрия карточек и полосы заголовков (в 96 dpi; масштабируется через
// dpiScale; кроме kFrame — рамка всегда в 1 пиксель). См. design-spec-v2 §3, §4.4.
static const int kTabsHeight = 36;   // высота полосы (вкл. верхнюю рамку и линию divider)
static const int kTabFirstX  = 5;    // первая вкладка — с x = 5 от края карточки
static const int kTabPadX    = 8;    // поля текста внутри вкладки (текст на x = 13)
static const int kTabGap     = 0;    // между вкладками
static const int kTabTextH   = 33;   // текст — по центру верхних 33 px полосы
static const int kTabHoverY0 = 6;    // подложка наведения: y = 6…31, радиус 4
static const int kTabHoverY1 = 31;
static const int kTabHoverR  = 4;
static const int kTabIndW    = 16;   // индикатор активной вкладки 16×3, радиус 1.5,
static const int kTabIndY0   = 28;   // y = 28…31 от верха карточки
static const int kTabIndY1   = 31;
static const int kMargin     = 8;    // поле между карточками и краем окна (слева/справа/снизу)
static const int kMarginTop  = 4;    // сверху — под панелью инструментов
static const int kFrame      = 1;    // рамка карточки
static const int kCardRadius = 8;    // скругление карточки
static const int kCardBottom = 4;    // нижнее поле карточки под содержимым (место под скругление)
static const int kSplitLine  = 2;    // линия разделителя при перетаскивании

// Сглаженный угол карточки: квадрат R×R с левым верхним углом (x, y).
// corner: 0 — левый верхний, 1 — правый верхний, 2 — левый нижний, 3 — правый
// нижний. Под углом — chrome, дуга рамки — stroke, внутри — surface. Рисуется
// скруглённый прямоугольник 2R×2R, обрезанный по квадрату: в квадрат попадает
// ровно один его угол. Рамка — разность двух концентрических фигур (stroke с
// радиусом R и surface с радиусом R−1, сдвинутая на пиксель), так обе кромки
// дуги получаются сглаженными.
static void cardCorner(HDC dc, int x, int y, int R, int corner, const Palette& pal) {
    const RECT tile = {x, y, x + R, y + R};
    fillRect(dc, tile, pal.chrome);
    RECT big = {x, y, x + 2 * R, y + 2 * R};
    if (corner & 1) OffsetRect(&big, -R, 0);
    if (corner & 2) OffsetRect(&big, 0, -R);
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, tile.left, tile.top, tile.right, tile.bottom);
    aaRoundRect(dc, big, float(R), pal.stroke);
    RECT in = big;
    InflateRect(&in, -kFrame, -kFrame);
    aaRoundRect(dc, in, float(R - kFrame), pal.surface);
    RestoreDC(dc, saved);
}

const wchar_t* dockZoneName(DockZone z) {
    switch (z) {
        case DZ_LEFT:   return L"Слева";
        case DZ_CENTER: return L"В центре";
        case DZ_RIGHT:  return L"Справа";
        case DZ_BOTTOM: return L"Снизу";
        default:        return L"Скрыта";
    }
}

// ---------------------------------------------------------------------------
bool DockHost::create(HWND parent, HINSTANCE inst) {
    inst_ = inst;
    leftW_   = dpiScale(270);
    rightW_  = dpiScale(300);
    bottomH_ = dpiScale(230);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockHost::wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;          // фон рисуем сами (WM_ERASEBKGND)
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW tc{};
    tc.cbSize = sizeof(tc);
    // Полоса рисует верх карточки целиком, правый угол зависит от ширины —
    // при изменении размера перерисовываем всё окно (буфер — без мерцания).
    tc.style = CS_HREDRAW | CS_VREDRAW;
    tc.lpfnWndProc = &DockHost::tabsProc;
    tc.hInstance = inst;
    tc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    tc.hbrBackground = nullptr;
    tc.lpszClassName = kTabsClass;
    RegisterClassExW(&tc);

    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                            0, 0, 100, 100, parent, nullptr, inst, this);
    if (!hwnd_) return false;

    for (int z = 0; z < DZ_ZONES; ++z) {
        // Идентификатор окна = 1000 + зона: по нему полоса узнаёт свою зону.
        zones_[z].tabs = CreateWindowExW(
            0, kTabsClass, L"", WS_CHILD | WS_CLIPSIBLINGS,
            0, 0, 10, 10, hwnd_, HMENU(INT_PTR(1000 + z)), inst, this);
    }
    return true;
}

LRESULT CALLBACK DockHost::wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    DockHost* self = reinterpret_cast<DockHost*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(h, GWLP_USERDATA, LONG_PTR(cs->lpCreateParams));
        return DefWindowProcW(h, m, w, l);
    }
    if (!self) return DefWindowProcW(h, m, w, l);
    return self->proc(h, m, w, l);
}

LRESULT CALLBACK DockHost::tabsProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    DockHost* self = reinterpret_cast<DockHost*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(h, GWLP_USERDATA, LONG_PTR(cs->lpCreateParams));
        return DefWindowProcW(h, m, w, l);
    }
    if (!self) return DefWindowProcW(h, m, w, l);
    const int id = int(GetWindowLongPtrW(h, GWLP_ID)) - 1000;
    if (id < 0 || id >= DZ_ZONES) return DefWindowProcW(h, m, w, l);
    return self->tabsMsg(DockZone(id), h, m, w, l);
}

// ---------------------------------------------------------------------------
int DockHost::addPanel(const wchar_t* title, HWND content, DockZone z) {
    DockPanel p;
    p.id = nextId_++;
    p.title = title;
    p.content = content;
    p.zone = z;
    p.defaultZone = z;
    p.visible = true;
    panels_.push_back(p);
    SetParent(content, hwnd_);
    zones_[z].ids.push_back(p.id);
    if (zones_[z].active < 0) zones_[z].active = p.id;
    rebuildTabs(z);
    relayout();
    return p.id;
}

DockPanel* DockHost::find(int id) {
    for (auto& p : panels_) if (p.id == id) return &p;
    return nullptr;
}

void DockHost::moveTo(int panelId, DockZone z) {
    DockPanel* p = find(panelId);
    if (!p) return;
    if (z >= DZ_ZONES) { setVisible(panelId, false); return; }
    const DockZone old = p->zone;
    if (old == z && p->visible) return;

    auto& src = zones_[old].ids;
    src.erase(std::remove(src.begin(), src.end(), panelId), src.end());
    if (zones_[old].active == panelId) {
        // Активной в прежней зоне становится первая ВИДИМАЯ панель: первая по
        // списку могла быть скрыта, и тогда зона оставалась пустой карточкой
        // с вкладками, ни одна из которых не выбрана.
        zones_[old].active = -1;
        for (int id : src) {
            const DockPanel* q = find(id);
            if (q && q->visible) { zones_[old].active = id; break; }
        }
    }

    p->zone = z;
    p->visible = true;
    zones_[z].ids.push_back(panelId);
    zones_[z].active = panelId;

    rebuildTabs(old);
    rebuildTabs(z);
    relayout();
}

void DockHost::setVisible(int panelId, bool on) {
    DockPanel* p = find(panelId);
    if (!p || p->visible == on) return;
    p->visible = on;
    // Панель, которую показали из меню «Вид», выходит вперёд: иначе в зоне с
    // другой активной вкладкой появлялась лишь ещё одна вкладка, и казалось,
    // что пункт меню не сработал.
    if (on) zones_[p->zone].active = panelId;
    if (!on && zones_[p->zone].active == panelId) {
        zones_[p->zone].active = -1;
        for (int id : zones_[p->zone].ids) {
            DockPanel* q = find(id);
            if (q && q->visible) { zones_[p->zone].active = id; break; }
        }
    }
    rebuildTabs(p->zone);
    relayout();
}

bool DockHost::isVisible(int panelId) const {
    for (const auto& p : panels_) if (p.id == panelId) return p.visible;
    return false;
}

void DockHost::activate(int panelId) {
    DockPanel* p = find(panelId);
    if (!p) return;
    if (!p->visible) { setVisible(panelId, true); return; }
    zones_[p->zone].active = panelId;
    rebuildTabs(p->zone);
    relayout();
    SetFocus(p->content);
}

int DockHost::activePanel(DockZone z) const {
    return (z < DZ_ZONES) ? zones_[z].active : -1;
}

// ------------------------------------------------------------- Вкладки -----
// Пересчитать список видимых вкладок зоны и их прямоугольники. Ширина вкладки
// — по тексту полужирным шрифтом, чтобы при смене активной вкладки соседи
// не сдвигались.
void DockHost::rebuildTabs(DockZone z) {
    Zone& Z = zones_[z];
    Z.items.clear();
    Z.hot = -1;
    HDC dc = GetDC(Z.tabs);
    HGDIOBJ oldFont = SelectObject(dc, uiFontBold());
    const int h = dpiScale(kTabsHeight);
    int x = dpiScale(kTabFirstX);
    int sel = -1;
    for (int id : Z.ids) {
        DockPanel* p = find(id);
        if (!p || !p->visible) continue;
        SIZE sz{};
        GetTextExtentPoint32W(dc, p->title.c_str(), int(p->title.size()), &sz);
        Tab t;
        t.id = id;
        t.rc = {x, 0, x + sz.cx + 2 * dpiScale(kTabPadX), h};
        x = t.rc.right + dpiScale(kTabGap);
        if (id == Z.active) sel = int(Z.items.size());
        Z.items.push_back(t);
    }
    SelectObject(dc, oldFont);
    ReleaseDC(Z.tabs, dc);
    if (Z.items.empty()) {
        Z.active = -1;
    } else if (sel < 0) {
        // Активная панель исчезла — берём первую видимую.
        Z.active = Z.items.front().id;
    }
    InvalidateRect(Z.tabs, nullptr, FALSE);
}

int DockHost::tabAt(DockZone z, POINT pt) const {
    const Zone& Z = zones_[z];
    for (size_t i = 0; i < Z.items.size(); ++i)
        if (PtInRect(&Z.items[i].rc, pt)) return int(i);
    return -1;
}

// Полоса рисует верх карточки целиком: chrome по углам, сглаженные дуги
// рамки, заливку surface, боковые и верхнюю рамки, линию divider в последней
// строке и сами вкладки. Цвета берутся из палитры при каждой отрисовке —
// тема может смениться на лету.
void DockHost::paintTabs(DockZone z, HDC dc, const RECT& rc) {
    const Zone& Z = zones_[z];
    const Palette& pal = palette();
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const int R = dpiScale(kCardRadius);

    fillRect(dc, rc, pal.surface);
    fillRect(dc, RECT{0, 0, w, kFrame}, pal.stroke);
    fillRect(dc, RECT{0, 0, kFrame, h}, pal.stroke);
    fillRect(dc, RECT{w - kFrame, 0, w, h}, pal.stroke);
    if (w >= 2 * R && h >= R) {
        cardCorner(dc, 0, 0, R, 0, pal);
        cardCorner(dc, w - R, 0, R, 1, pal);
    }
    fillRect(dc, RECT{kFrame, h - 1, w - kFrame, h}, pal.divider);

    // Вкладки не должны залезать на рамку и линию, даже если не помещаются.
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, kFrame, kFrame, w - kFrame, h - 1);
    SetBkMode(dc, TRANSPARENT);
    const int textH = dpiScale(kTabTextH);
    const int indW = dpiScale(kTabIndW);
    for (size_t i = 0; i < Z.items.size(); ++i) {
        const Tab& t = Z.items[i];
        const bool active = (t.id == Z.active);
        const bool hot = (int(i) == Z.hot) && !active;
        if (hot) {
            // Подложка наведения — сглаженная, радиус 4.
            const RECT hb = {t.rc.left, dpiScale(kTabHoverY0), t.rc.right, dpiScale(kTabHoverY1)};
            aaRoundRect(dc, hb, float(dpiScale(kTabHoverR)), pal.tabHover);
        }
        HGDIOBJ oldFont = SelectObject(dc, active ? uiFontBold() : uiFont());
        SetTextColor(dc, (active || hot) ? pal.text : pal.textMuted);
        RECT tr = {t.rc.left, 0, t.rc.right, textH};
        DockPanel* p = const_cast<DockHost*>(this)->find(t.id);
        if (p)
            DrawTextW(dc, p->title.c_str(), -1, &tr,
                      DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, oldFont);
        if (active) {
            // Индикатор активной вкладки — пилюля 16×3 по центру под текстом.
            const int cx = (t.rc.left + t.rc.right) / 2;
            const RECT ind = {cx - indW / 2, dpiScale(kTabIndY0),
                              cx - indW / 2 + indW, dpiScale(kTabIndY1)};
            aaRoundRect(dc, ind, (ind.bottom - ind.top) / 2.0f, pal.accent);
        }
    }
    RestoreDC(dc, saved);
}

LRESULT DockHost::tabsMsg(DockZone z, HWND h, UINT m, WPARAM w, LPARAM l) {
    Zone& Z = zones_[z];
    switch (m) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        // Через буфер в памяти: полоса перерисовывается при каждом движении
        // курсора, и без буфера текст заметно мигает.
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        paintTabs(z, mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const int idx = tabAt(z, pt);
        if (idx >= 0) {
            tabDragPanel_ = Z.items[size_t(idx)].id;
            tabDragStart_ = pt;
            tabDragging_ = false;
            Z.active = tabDragPanel_;
            rebuildTabs(z);
            relayout();
            SetCapture(h);
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (GetCapture() != h || tabDragPanel_ < 0) {
            // Подсветка вкладки под курсором.
            const int idx = tabAt(z, pt);
            if (idx != Z.hot) {
                Z.hot = idx;
                InvalidateRect(h, nullptr, FALSE);
            }
            if (!Z.tracking) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
                Z.tracking = true;
            }
            return 0;
        }
        if (!tabDragging_) {
            if (abs(pt.x - tabDragStart_.x) < 8 && abs(pt.y - tabDragStart_.y) < 8)
                return 0;
            tabDragging_ = true;
            SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
        }
        POINT host = pt;
        MapWindowPoints(h, hwnd_, &host, 1);
        const DockZone target = zoneAtPoint(host);
        RECT rc;
        GetClientRect(hwnd_, &rc);
        RECT hint = rc;
        const int W = rc.right - rc.left, H = rc.bottom - rc.top;
        if (target == DZ_LEFT)        hint.right = rc.left + W / 5;
        else if (target == DZ_RIGHT)  hint.left = rc.right - W / 5;
        else if (target == DZ_BOTTOM) hint.top = rc.bottom - H / 4;
        else { hint.left = rc.left + W / 5; hint.right = rc.right - W / 5;
               hint.bottom = rc.bottom - H / 4; }
        drawHint(&hint);
        SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
        return 0;
    }

    case WM_MOUSELEAVE:
        Z.tracking = false;
        if (Z.hot >= 0) {
            Z.hot = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP: {
        // Состояние переноса забираем ДО ReleaseCapture: она синхронно шлёт
        // WM_CAPTURECHANGED, а тот сбрасывает tabDragging_/tabDragPanel_ —
        // иначе вкладка так и не переезжала в другую зону.
        const bool dragging = tabDragging_;
        const int panel = tabDragPanel_;
        tabDragging_ = false;
        tabDragPanel_ = -1;
        if (dragging) drawHint(nullptr);
        if (GetCapture() == h) ReleaseCapture();
        if (dragging && panel >= 0) {
            POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            MapWindowPoints(h, hwnd_, &pt, 1);
            const DockZone target = zoneAtPoint(pt);
            moveTo(panel, target);
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const int idx = tabAt(z, pt);
        if (idx >= 0) {
            POINT sp = pt;
            ClientToScreen(h, &sp);
            showPanelMenu(Z.items[size_t(idx)].id, sp);
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        if (tabDragging_) drawHint(nullptr);
        tabDragging_ = false;
        tabDragPanel_ = -1;
        break;

    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

void DockHost::syncVisibility() {
    for (auto& p : panels_) {
        const bool show = p.visible && (zones_[p.zone].active == p.id);
        ShowWindow(p.content, show ? SW_SHOW : SW_HIDE);
    }
}

// ----------------------------------------------------------- Раскладка -----
RECT DockHost::workRect() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int mx = dpiScale(kMargin);
    rc.left += mx;
    rc.right -= mx;
    rc.top += dpiScale(kMarginTop);
    rc.bottom -= mx;
    if (rc.right < rc.left) rc.right = rc.left;
    if (rc.bottom < rc.top) rc.bottom = rc.top;
    return rc;
}

// Ограничения применяем к КОПИЯМ: окно во время создания ещё крошечное,
// и если «подрезать» сохранённые размеры зон по нему, они уже не вернутся.
void DockHost::zoneSizes(int& lw, int& rw, int& bh) const {
    const RECT rc = workRect();
    const int W = rc.right - rc.left, H = rc.bottom - rc.top;
    lw = leftW_; rw = rightW_; bh = bottomH_;
    if (lw > W / 2)  lw = W / 2;
    if (rw > W / 2)  rw = W / 2;
    if (bh > H * 2 / 3) bh = H * 2 / 3;
    if (lw < kMinZone) lw = kMinZone;
    if (rw < kMinZone) rw = kMinZone;
    if (bh < kMinZone) bh = kMinZone;
}

void DockHost::relayout() {
    if (!hwnd_) return;
    RECT full;
    GetClientRect(hwnd_, &full);
    const RECT rc = workRect();

    auto zoneUsed = [&](DockZone z) {
        for (int id : zones_[z].ids) {
            const DockPanel* p = const_cast<DockHost*>(this)->find(id);
            if (p && p->visible) return true;
        }
        return false;
    };

    const bool useL = zoneUsed(DZ_LEFT);
    const bool useR = zoneUsed(DZ_RIGHT);
    const bool useB = zoneUsed(DZ_BOTTOM);
    const bool useC = zoneUsed(DZ_CENTER);

    int lw, rw, bh;
    zoneSizes(lw, rw, bh);
    const int gap = dpiScale(kSplitter);

    RECT work = rc;
    RECT zr[DZ_ZONES]{};

    if (useB) {
        zr[DZ_BOTTOM] = {work.left, work.bottom - bh, work.right, work.bottom};
        work.bottom -= bh + gap;
    }
    if (useL) {
        zr[DZ_LEFT] = {work.left, work.top, work.left + lw, work.bottom};
        work.left += lw + gap;
    }
    if (useR) {
        zr[DZ_RIGHT] = {work.right - rw, work.top, work.right, work.bottom};
        work.right -= rw + gap;
    }
    zr[DZ_CENTER] = work;
    if (!useC) {
        // Центр пуст — отдаём место соседям, чтобы не было «дырки».
        if (useL) { zr[DZ_LEFT].right = work.right; }
        else if (useR) { zr[DZ_RIGHT].left = work.left; }
    }

    const int tabsH = dpiScale(kTabsHeight);
    const int cardB = dpiScale(kCardBottom);
    HDWP dwp = BeginDeferWindowPos(int(panels_.size()) + DZ_ZONES);
    for (int z = 0; z < DZ_ZONES; ++z) {
        const bool used = (z == DZ_LEFT ? useL : z == DZ_RIGHT ? useR :
                           z == DZ_BOTTOM ? useB : useC);
        zones_[z].used = used;
        if (!used) {
            dwp = DeferWindowPos(dwp, zones_[z].tabs, nullptr, 0, 0, 0, 0,
                                 SWP_NOZORDER | SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE);
            continue;
        }
        RECT r = zr[z];
        dwp = DeferWindowPos(dwp, zones_[z].tabs, HWND_BOTTOM, r.left, r.top,
                             r.right - r.left, tabsH, SWP_SHOWWINDOW);

        // Карточка — вся зона. Верх (полоса 36 px) рисует окно вкладок,
        // боковые рамки и нижнюю полосу 4 px со скруглёнными углами — сам док.
        // Содержимое: {left+1, top+36, right−1, bottom−4}.
        zones_[z].card = r;
        RECT cr = {r.left + kFrame, r.top + tabsH, r.right - kFrame, r.bottom - cardB};
        if (cr.right < cr.left) cr.right = cr.left;
        if (cr.bottom < cr.top) cr.bottom = cr.top;

        for (int id : zones_[z].ids) {
            DockPanel* p = find(id);
            if (!p) continue;
            const bool show = p->visible && (zones_[z].active == id);
            if (!show) {
                dwp = DeferWindowPos(dwp, p->content, nullptr, 0, 0, 0, 0,
                                     SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_HIDEWINDOW);
            } else {
                dwp = DeferWindowPos(dwp, p->content, HWND_TOP, cr.left, cr.top,
                                     cr.right - cr.left, cr.bottom - cr.top, SWP_SHOWWINDOW);
            }
        }
    }
    EndDeferWindowPos(dwp);

    // Перерисовываем только «щели» между зонами: сами зоны закрыты дочерними
    // окнами и уже перерисовали себя. Прежний InvalidateRect по всему окну
    // стирал фон под каждым движением разделителя — отсюда и мерцание.
    HRGN gaps = CreateRectRgnIndirect(&full);
    HRGN zone = CreateRectRgn(0, 0, 0, 0);
    for (int z = 0; z < DZ_ZONES; ++z) {
        if (!zones_[z].used) continue;
        const RECT& c = zones_[z].card;
        SetRectRgn(zone, c.left + kFrame, c.top + tabsH, c.right - kFrame, c.bottom - cardB);
        CombineRgn(gaps, gaps, zone, RGN_DIFF);
        SetRectRgn(zone, zr[z].left, zr[z].top, zr[z].right, zr[z].top + tabsH);
        CombineRgn(gaps, gaps, zone, RGN_DIFF);
    }
    InvalidateRgn(hwnd_, gaps, TRUE);
    DeleteObject(zone);
    DeleteObject(gaps);
}

// ---------------------------------------------------------------------------
int DockHost::splitterHit(POINT p) const {
    const RECT rc = workRect();
    auto used = [&](DockZone z) {
        for (int id : zones_[z].ids) {
            for (const auto& q : panels_) if (q.id == id && q.visible) return true;
        }
        return false;
    };
    int lw, rw, bh;
    zoneSizes(lw, rw, bh);
    const int gap = dpiScale(kSplitter);

    RECT work = rc;
    if (used(DZ_BOTTOM)) {
        const int y = work.bottom - bh - gap;
        if (p.y >= y && p.y < y + gap) return 3;
        work.bottom -= bh + gap;
    }
    if (used(DZ_LEFT)) {
        const int x = work.left + lw;
        if (p.x >= x && p.x < x + gap && p.y < work.bottom) return 1;
        work.left += lw + gap;
    }
    if (used(DZ_RIGHT)) {
        const int x = work.right - rw - gap;
        if (p.x >= x && p.x < x + gap && p.y < work.bottom) return 2;
    }
    return 0;
}

// Прямоугольник зазора разделителя s (1 — левый, 2 — правый, 3 — нижний)
// по текущей раскладке; false — такого разделителя сейчас нет.
bool DockHost::splitterRect(int s, RECT& out) const {
    const RECT rc = workRect();
    int lw, rw, bh;
    zoneSizes(lw, rw, bh);
    const int gap = dpiScale(kSplitter);
    RECT work = rc;
    if (zones_[DZ_BOTTOM].used) {
        if (s == 3) { out = {rc.left, work.bottom - bh - gap, rc.right, work.bottom - bh}; return true; }
        work.bottom -= bh + gap;
    }
    if (zones_[DZ_LEFT].used) {
        if (s == 1) { out = {work.left + lw, work.top, work.left + lw + gap, work.bottom}; return true; }
        work.left += lw + gap;
    }
    if (zones_[DZ_RIGHT].used && s == 2) {
        out = {work.right - rw - gap, work.top, work.right - rw, work.bottom};
        return true;
    }
    return false;
}

void DockHost::invalidateSplitter(int s) {
    RECT r;
    if (splitterRect(s, r)) InvalidateRect(hwnd_, &r, FALSE);
}

// Фон дока: chrome, нижняя часть карточек (боковые рамки ниже полосы
// вкладок и нижняя полоса со скруглёнными углами) и линия перетаскиваемого
// разделителя. Рисуется в буфер; дочерние окна отсекает WS_CLIPCHILDREN.
void DockHost::paintHost(HDC dc, const RECT& clip) {
    const Palette& pal = palette();
    fillRect(dc, clip, pal.chrome);
    const int tabsH = dpiScale(kTabsHeight);
    const int R = dpiScale(kCardRadius);
    for (int z = 0; z < DZ_ZONES; ++z) {
        if (!zones_[z].used) continue;
        const RECT& c = zones_[z].card;
        const RECT body = {c.left, c.top + tabsH, c.right, c.bottom};
        RECT tmp;
        if (!IntersectRect(&tmp, &body, &clip)) continue;
        fillRect(dc, RECT{body.left + kFrame, body.top, body.right - kFrame, body.bottom - kFrame}, pal.surface);
        fillRect(dc, RECT{body.left, body.top, body.left + kFrame, body.bottom}, pal.stroke);
        fillRect(dc, RECT{body.right - kFrame, body.top, body.right, body.bottom}, pal.stroke);
        fillRect(dc, RECT{body.left, body.bottom - kFrame, body.right, body.bottom}, pal.stroke);
        // Совсем маленькая карточка (окно сжато) — без скруглений.
        if (body.right - body.left >= 2 * R && body.bottom - body.top >= R) {
            cardCorner(dc, body.left, body.bottom - R, R, 2, pal);
            cardCorner(dc, body.right - R, body.bottom - R, R, 3, pal);
        }
    }
    // Разделитель — сам зазор, без линии; при перетаскивании — линия accent
    // посередине зазора.
    RECT g;
    if (dragSplitter_ && splitterRect(dragSplitter_, g)) {
        const int lw = dpiScale(kSplitLine);
        if (dragSplitter_ == 3) {
            g.top += (g.bottom - g.top - lw) / 2;
            g.bottom = g.top + lw;
        } else {
            g.left += (g.right - g.left - lw) / 2;
            g.right = g.left + lw;
        }
        fillRect(dc, g, pal.accent);
    }
}

DockZone DockHost::zoneAtPoint(POINT p) const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int W = rc.right - rc.left, H = rc.bottom - rc.top;
    if (W <= 0 || H <= 0) return DZ_CENTER;
    if (p.y > rc.bottom - H / 4) return DZ_BOTTOM;
    if (p.x < rc.left + W / 5)   return DZ_LEFT;
    if (p.x > rc.right - W / 5)  return DZ_RIGHT;
    return DZ_CENTER;
}

void DockHost::drawHint(const RECT* r) {
    HDC dc = GetDC(hwnd_);
    if (hintShown_) {
        // Стираем предыдущую рамку тем же XOR-рисованием.
        PatBlt(dc, hintRect_.left, hintRect_.top, hintRect_.right - hintRect_.left, 3, DSTINVERT);
        PatBlt(dc, hintRect_.left, hintRect_.bottom - 3, hintRect_.right - hintRect_.left, 3, DSTINVERT);
        PatBlt(dc, hintRect_.left, hintRect_.top + 3, 3, hintRect_.bottom - hintRect_.top - 6, DSTINVERT);
        PatBlt(dc, hintRect_.right - 3, hintRect_.top + 3, 3, hintRect_.bottom - hintRect_.top - 6, DSTINVERT);
        hintShown_ = false;
    }
    if (r) {
        hintRect_ = *r;
        PatBlt(dc, r->left, r->top, r->right - r->left, 3, DSTINVERT);
        PatBlt(dc, r->left, r->bottom - 3, r->right - r->left, 3, DSTINVERT);
        PatBlt(dc, r->left, r->top + 3, 3, r->bottom - r->top - 6, DSTINVERT);
        PatBlt(dc, r->right - 3, r->top + 3, 3, r->bottom - r->top - 6, DSTINVERT);
        hintShown_ = true;
    }
    ReleaseDC(hwnd_, dc);
}

void DockHost::showPanelMenu(int panelId, POINT screenPt) {
    DockPanel* p = find(panelId);
    if (!p) return;
    HMENU m = CreatePopupMenu();
    for (int z = 0; z < DZ_ZONES; ++z) {
        AppendMenuW(m, MF_STRING | (p->zone == DZ_ZONES ? 0u : (p->zone == z ? MF_CHECKED : 0u)),
                    UINT_PTR(100 + z), dockZoneName(DockZone(z)));
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 200, L"Скрыть панель");
    const int r = int(TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y,
                                     0, hwnd_, nullptr));
    DestroyMenu(m);
    if (r >= 100 && r < 100 + DZ_ZONES) moveTo(panelId, DockZone(r - 100));
    else if (r == 200) setVisible(panelId, false);
}

// ---------------------------------------------------------------------------
LRESULT DockHost::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE:
        relayout();
        syncVisibility();
        return 0;

    case WM_SETCURSOR: {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(h, &p);
        const int s = splitterHit(p);
        if (s == 3) { SetCursor(LoadCursor(nullptr, IDC_SIZENS)); return TRUE; }
        if (s) { SetCursor(LoadCursor(nullptr, IDC_SIZEWE)); return TRUE; }
        break;
    }

    case WM_LBUTTONDOWN: {
        POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const int s = splitterHit(p);
        if (s) {
            dragSplitter_ = s;
            dragStart_ = p;
            dragStartSize_ = (s == 1) ? leftW_ : (s == 2) ? rightW_ : bottomH_;
            SetCapture(h);
            invalidateSplitter(s);   // показать линию перетаскивания
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!dragSplitter_) break;
        POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        const RECT rc = workRect();
        const int W = rc.right - rc.left, H = rc.bottom - rc.top;
        auto clamp = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
        const int before = (dragSplitter_ == 1) ? leftW_ : (dragSplitter_ == 2) ? rightW_ : bottomH_;
        if (dragSplitter_ == 1)
            leftW_ = clamp(dragStartSize_ + (p.x - dragStart_.x), kMinZone, (W / 2 > kMinZone) ? W / 2 : kMinZone);
        else if (dragSplitter_ == 2)
            rightW_ = clamp(dragStartSize_ - (p.x - dragStart_.x), kMinZone, (W / 2 > kMinZone) ? W / 2 : kMinZone);
        else
            bottomH_ = clamp(dragStartSize_ - (p.y - dragStart_.y), kMinZone, (H * 2 / 3 > kMinZone) ? H * 2 / 3 : kMinZone);
        const int after = (dragSplitter_ == 1) ? leftW_ : (dragSplitter_ == 2) ? rightW_ : bottomH_;
        // Мышь шевельнулась, а размер упёрся в ограничение — перекладывать нечего.
        if (after != before) { relayout(); UpdateWindow(h); }
        return 0;
    }

    case WM_LBUTTONUP:
        if (dragSplitter_) {
            const int s = dragSplitter_;
            dragSplitter_ = 0;
            ReleaseCapture();
            invalidateSplitter(s);   // убрать линию перетаскивания
        }
        return 0;

    case WM_CAPTURECHANGED:
        if (dragSplitter_) {
            const int s = dragSplitter_;
            dragSplitter_ = 0;
            invalidateSplitter(s);
        }
        return 0;

    // Фон (chrome) и нижнюю часть карточек рисует WM_PAINT через буфер:
    // если залить chrome здесь, а карточку поверх в WM_PAINT, нижняя полоса
    // карточек мигает при каждом движении разделителя.
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        const RECT& u = ps.rcPaint;
        const int pw = u.right - u.left, ph = u.bottom - u.top;
        if (pw > 0 && ph > 0) {
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
            HGDIOBJ old = SelectObject(mem, bmp);
            SetViewportOrgEx(mem, -u.left, -u.top, nullptr);
            paintHost(mem, u);
            SetViewportOrgEx(mem, 0, 0, nullptr);
            BitBlt(dc, u.left, u.top, pw, ph, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
        }
        EndPaint(h, &ps);
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------ Сохранение ----
std::string DockHost::saveLayout() const {
    char b[64];
    std::string s;
    std::snprintf(b, sizeof(b), "%d,%d,%d;", leftW_, rightW_, bottomH_);
    s = b;
    for (const auto& p : panels_) {
        std::snprintf(b, sizeof(b), "%d:%d:%d,", p.id, int(p.zone), p.visible ? 1 : 0);
        s += b;
    }
    return s;
}

void DockHost::loadLayout(const std::string& s) {
    const size_t sc = s.find(';');
    if (sc == std::string::npos) return;
    if (std::sscanf(s.c_str(), "%d,%d,%d", &leftW_, &rightW_, &bottomH_) != 3) return;

    for (int z = 0; z < DZ_ZONES; ++z) { zones_[z].ids.clear(); zones_[z].active = -1; }

    size_t pos = sc + 1;
    while (pos < s.size()) {
        const size_t comma = s.find(',', pos);
        const std::string item = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (!item.empty()) {
            int id = 0, z = 0, vis = 1;
            if (std::sscanf(item.c_str(), "%d:%d:%d", &id, &z, &vis) == 3) {
                DockPanel* p = find(id);
                if (p && z >= 0 && z < DZ_ZONES) {
                    p->zone = DockZone(z);
                    p->visible = (vis != 0);
                    zones_[z].ids.push_back(id);
                    if (p->visible && zones_[z].active < 0) zones_[z].active = id;
                }
            }
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    // Панели, которых не было в сохранённой раскладке, возвращаем в центр.
    for (auto& p : panels_) {
        bool placed = false;
        for (int z = 0; z < DZ_ZONES && !placed; ++z)
            for (int id : zones_[z].ids) if (id == p.id) { placed = true; break; }
        if (!placed) {
            p.zone = DZ_CENTER;
            p.visible = true;
            zones_[DZ_CENTER].ids.push_back(p.id);
            if (zones_[DZ_CENTER].active < 0) zones_[DZ_CENTER].active = p.id;
        }
    }
    for (int z = 0; z < DZ_ZONES; ++z) rebuildTabs(DockZone(z));
    relayout();
}

void DockHost::resetLayout() {
    leftW_ = dpiScale(260);
    rightW_ = dpiScale(280);
    bottomH_ = dpiScale(220);
    for (int z = 0; z < DZ_ZONES; ++z) { zones_[z].ids.clear(); zones_[z].active = -1; }
    for (auto& p : panels_) {
        p.visible = true;
        p.zone = p.defaultZone;
        zones_[p.zone].ids.push_back(p.id);
        if (zones_[p.zone].active < 0) zones_[p.zone].active = p.id;
    }
    for (int z = 0; z < DZ_ZONES; ++z) rebuildTabs(DockZone(z));
    relayout();
}

}  // namespace ui
