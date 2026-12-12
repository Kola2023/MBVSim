// Панели интерфейса: дерево проекта, таблица данных, монитор обмена,
// журнал и свойства. Каждая панель — самостоятельное дочернее окно.
#include "dock.h"
#include "resource.h"
#include "ui.h"

#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cstdio>
#include <set>

namespace ui {

extern DockHost g_dock;
extern int g_panelTree, g_panelGrid, g_panelMon, g_panelEvents, g_panelLog, g_panelProps;

// ===========================================================================
//        Общая отрисовка списков и дерева (design-spec-v2 §4.5–4.9, §5.5–5.6)
// ===========================================================================
// Кисть карточки — из темы (пересоздаётся сама при смене цвета).
static HBRUSH surfaceBrush() { return themeSurfaceBrush(); }

// Фон хоста панели — цвет карточки (вместо COLOR_WINDOW класса окна: в тёмной
// теме он оставался белым).
static void eraseSurface(HWND h, HDC dc) {
    RECT rc;
    GetClientRect(h, &rc);
    fillRect(dc, rc, palette().surface);
}

// Шеврон дерева 8 px: сглаженная ломаная толщиной ~1 px. Покрытие пикселя —
// по расстоянию до двух отрезков, вывод — AlphaBlend, как у aaRoundRect.
static void aaChevron(HDC dc, int cx, int cy, bool down, COLORREF c) {
    const float s = dpiScale(100) / 100.0f;
    const int box = int(std::ceil(10 * s)) + 2;
    const int ox = cx - box / 2, oy = cy - box / 2;
    // Точки в системе 8×8 макета (центр — 4,4), переводим в пиксели коробки.
    const float P[2][3][2] = {{{2.4f, 0.8f}, {5.6f, 4.0f}, {2.4f, 7.2f}},     // вправо
                              {{0.8f, 2.4f}, {4.0f, 5.6f}, {7.2f, 2.4f}}};    // вниз
    float pt[3][2];
    for (int i = 0; i < 3; ++i) {
        pt[i][0] = (cx - ox) + (P[down][i][0] - 4.0f) * s;
        pt[i][1] = (cy - oy) + (P[down][i][1] - 4.0f) * s;
    }
    const float half = 0.6f * s;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = box;
    bi.bmiHeader.biHeight = -box;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); DeleteDC(mem); return; }
    HGDIOBJ old = SelectObject(mem, bmp);
    auto* px = static_cast<BYTE*>(bits);
    auto segDist = [](float x, float y, const float* a, const float* b) {
        const float vx = b[0] - a[0], vy = b[1] - a[1];
        float t = ((x - a[0]) * vx + (y - a[1]) * vy) / (vx * vx + vy * vy);
        t = std::min(1.0f, std::max(0.0f, t));
        const float dx = x - (a[0] + t * vx), dy = y - (a[1] + t * vy);
        return std::sqrt(dx * dx + dy * dy);
    };
    for (int y = 0; y < box; ++y)
        for (int x = 0; x < box; ++x) {
            const float fx = x + 0.5f, fy = y + 0.5f;
            const float d = std::min(segDist(fx, fy, pt[0], pt[1]), segDist(fx, fy, pt[1], pt[2]));
            const float cov = std::min(1.0f, std::max(0.0f, half + 0.5f - d));
            const int a = int(cov * 255 + 0.5f);
            BYTE* p = px + (size_t(y) * size_t(box) + size_t(x)) * 4;
            p[0] = BYTE(GetBValue(c) * a / 255);
            p[1] = BYTE(GetGValue(c) * a / 255);
            p[2] = BYTE(GetRValue(c) * a / 255);
            p[3] = BYTE(a);
        }
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    AlphaBlend(dc, ox, oy, box, box, mem, 0, 0, box, box, bf);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// Цвет и вид точки качества по тексту ячейки (§1.4): хорошее — точка ok,
// нет ответа / сомнительно — точка warn, ошибка — точка err, данных ещё не
// было — кольцо stopped. Тексты дают разные протоколы, поэтому — по словам.
static void qualityLook(const std::wstring& t, COLORREF& c, bool& ring) {
    const Palette& p = palette();
    auto has = [&t](const wchar_t* s) { return t.find(s) != std::wstring::npos; };
    ring = false;
    c = CLR_NONE;
    if (t.empty() || t == L"—") return;
    if (has(L"недостоверно") || has(L"ошибка") || has(L"отказ") || has(L"испорч") ||
        has(L"неисправность") || has(L"тревога") || has(L"плохое") || has(L"не кодируется")) {
        c = p.err; return;
    }
    if (has(L"нет ответа") || has(L"нет связи") || has(L"устарело") || has(L"тайм-аут") ||
        has(L"сомнительное") || has(L"вручную") || has(L"не актуально") || has(L"замещено") ||
        has(L"блокировано") || has(L"переполнение") || has(L"вне работы") || has(L"перекрыт") ||
        has(L"не обновлялось")) {
        c = p.warn; return;
    }
    if (has(L"нет данных") || has(L"не прочитано") || has(L"не отправлялось")) {
        c = p.stopped; ring = true; return;
    }
    if (has(L"хорошее") || has(L"норма") || has(L"достоверно") || has(L"эмуляция") ||
        t.rfind(L"отправлено", 0) == 0) {
        c = p.ok; return;
    }
    c = p.err;
}

static ListLook g_lkGrid, g_lkMon, g_lkEvt, g_lkProps;

// Состояние канала для точки в дереве и строки «Состояние» свойств (§1.4).
// Тайм-ауты и ошибки — по росту счётчиков за последние 3 с: сами счётчики
// накопительные и о том, что происходит сейчас, не говорят.
enum LinkDot { LD_STOP = 0, LD_RUN, LD_CONN, LD_WARN, LD_ERR };
struct LinkDotMem {
    int      id = 0;
    uint64_t to = 0, er = 0, toAt = 0, erAt = 0;
    int      state = LD_STOP;
};
static std::vector<LinkDotMem> g_linkDots;

static int linkDotCompute(int id, LinkStats& st, uint64_t now) {
    const uint64_t to = st.errTimeout.load(), er = st.errCrc.load() + st.errOther.load();
    LinkDotMem* m = nullptr;
    for (auto& x : g_linkDots) if (x.id == id) { m = &x; break; }
    if (!m) {
        g_linkDots.push_back(LinkDotMem{});
        m = &g_linkDots.back();
        m->id = id;
        m->to = to;
        m->er = er;
    }
    if (to > m->to) m->toAt = now;
    if (er > m->er) m->erAt = now;
    m->to = to;
    m->er = er;
    // Канал, который не поднялся из-за ошибки (порт занят и т. п.), — красная
    // точка, а не «остановлен»: так видно, что его надо чинить.
    int s;
    if (st.getStatus().rfind("Ошибка", 0) == 0) s = LD_ERR;
    else if (!st.running.load()) s = LD_STOP;
    else if (m->erAt && now - m->erAt < 3000) s = LD_ERR;
    else if (m->toAt && now - m->toAt < 3000) s = LD_WARN;
    else s = st.connected.load() ? LD_CONN : LD_RUN;
    m->state = s;
    return s;
}

static int linkDotState(int id) {
    for (const auto& x : g_linkDots) if (x.id == id) return x.state;
    return LD_STOP;
}

// Цвет и вид точки по состоянию канала.
static void linkDotLook(int s, COLORREF& c, bool& ring) {
    const Palette& p = palette();
    switch (s) {
    case LD_RUN:  c = p.ok;   ring = true;  break;
    case LD_CONN: c = p.ok;   ring = false; break;
    case LD_WARN: c = p.warn; ring = false; break;
    case LD_ERR:  c = p.err;  ring = false; break;
    default:      c = p.stopped; ring = true; break;
    }
}

// ===========================================================================
//                             Дерево проекта
// ===========================================================================
static HWND g_tree = nullptr, g_treeHost = nullptr;
static std::vector<Selection> g_treeSel;   // lParam узла = индекс в этом векторе
static bool g_treeUpdating = false;

// Ключ узла — чтобы переживать перестроение дерева (развёрнутость, выбор).
static std::wstring treeKey(const Selection& s) {
    switch (s.kind) {
        case SEL_ROOT:   return L"R";
        case SEL_LINK:   return fmt(L"L%d", s.linkId);
        case SEL_DEVICE: return fmt(L"D%d", s.deviceId);
        case SEL_TABLE:  return fmt(L"T%d.%d", s.deviceId, int(s.table));
        case SEL_IECPOINTS: return fmt(L"I%d", s.deviceId);
        case SEL_MBUSRECORDS: return fmt(L"M%d", s.deviceId);
        case SEL_BACOBJECTS:  return fmt(L"B%d", s.deviceId);
        case SEL_EIPPOINTS:   return fmt(L"E%d", s.deviceId);
        case SEL_POLL:   return fmt(L"P%d", s.pollId);
        case SEL_WRITE:  return fmt(L"W%d", s.writeId);
        default:         return L"";
    }
}

// Множество развёрнутых узлов — заполняется перед перестроением.
static std::vector<std::wstring> g_expanded;
static bool g_treeFirstBuild = true;

static bool wasExpanded(const Selection& s) {
    const std::wstring k = treeKey(s);
    for (const auto& e : g_expanded) if (e == k) return true;
    return false;
}

static void collectExpanded(HWND tv, HTREEITEM item) {
    for (; item; item = TreeView_GetNextSibling(tv, item)) {
        TVITEMW it{};
        it.mask = TVIF_PARAM | TVIF_STATE;
        it.stateMask = TVIS_EXPANDED;
        it.hItem = item;
        if (TreeView_GetItem(tv, &it)) {
            const size_t idx = size_t(it.lParam);
            if ((it.state & TVIS_EXPANDED) && idx < g_treeSel.size())
                g_expanded.push_back(treeKey(g_treeSel[idx]));
        }
        HTREEITEM child = TreeView_GetChild(tv, item);
        if (child) collectExpanded(tv, child);
    }
}

static HTREEITEM treeAdd(HWND tv, HTREEITEM parent, const std::wstring& text,
                         const Selection& s, int icon = -1) {
    g_treeSel.push_back(s);
    TVINSERTSTRUCTW is{};
    is.hParent = parent;
    is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT | TVIF_PARAM;
    is.item.pszText = const_cast<wchar_t*>(text.c_str());
    is.item.lParam = LPARAM(g_treeSel.size() - 1);
    if (icon >= 0) {
        is.item.mask |= TVIF_IMAGE | TVIF_SELECTEDIMAGE;
        is.item.iImage = icon;
        is.item.iSelectedImage = icon;
    }
    return TreeView_InsertItem(tv, &is);
}

void treeRebuild() {
    if (!g_tree) return;
    App& a = App::get();

    // Запоминаем выбор и развёрнутые узлы, чтобы восстановить после перестроения.
    const Selection prev = a.sel;
    g_expanded.clear();
    collectExpanded(g_tree, TreeView_GetRoot(g_tree));

    g_treeUpdating = true;
    TreeView_DeleteAllItems(g_tree);
    g_treeSel.clear();

    Selection rootSel;
    rootSel.kind = SEL_ROOT;
    HTREEITEM root = treeAdd(g_tree, nullptr, toW(a.proj.title), rootSel, TVI_ROOT_);

    HTREEITEM restore = nullptr;
    const bool firstBuild = g_treeFirstBuild;
    std::lock_guard g(a.proj.cfgMtx);

    const uint64_t nowMs = nowMillis();
    for (const auto& link : a.proj.links) {
        // Состояние канала — точкой на значке (custom draw), а не знаком в
        // подписи: «●◌○» под Wine и в части шрифтов видны как «□».
        linkDotCompute(link.id, a.proj.statsFor(link.id), nowMs);
        std::wstring caption = fmt(L"%s — %s [%s]", toW(link.name).c_str(),
                                   toW(link.describe()).c_str(),
                                   link.role == ROLE_SLAVE ? L"slave" : L"master");
        Selection ls;
        ls.kind = SEL_LINK;
        ls.linkId = link.id;
        HTREEITEM hl = treeAdd(g_tree, root, caption, ls, TVI_LINK);
        if (prev.kind == SEL_LINK && prev.linkId == link.id) restore = hl;

        // У МЭК и M-Bus устройства есть и у мастера: картина станции, опрашиваемый прибор.
        if (link.role == ROLE_SLAVE || link.protocol != PROTO_MODBUS) {
            for (const auto& d : a.proj.devices) {
                if (d->linkId != link.id && d->linkId >= 0) continue;
                if (d->linkId < 0 && &link != &a.proj.links.front()) continue;  // «на всех» показываем один раз
                Selection ds;
                ds.kind = SEL_DEVICE;
                ds.linkId = link.id;
                ds.deviceId = d->id;
                std::wstring dc;
                if (link.protocol == PROTO_MBUS) {
                    std::lock_guard dg(d->mtx);
                    dc = d->mbus.secondary
                             ? fmt(L"%s — № %08u", toW(d->name).c_str(), unsigned(d->mbus.id))
                             : fmt(L"%s — адрес %u, № %08u", toW(d->name).c_str(),
                                   unsigned(d->unitId), unsigned(d->mbus.id));
                    if (!d->enabled) dc += L" (выкл.)";
                } else {
                    dc = fmt(L"%s — Unit %u%s", toW(d->name).c_str(),
                             unsigned(d->unitId), d->enabled ? L"" : L" (выкл.)");
                }
                HTREEITEM hd = treeAdd(g_tree, hl, dc, ds, TVI_DEVICE);
                if (prev.kind == SEL_DEVICE && prev.deviceId == d->id) restore = hd;

                // Показываем только заведённые листы: таблицы, которой у прибора
                // нет, в дереве быть не должно — четыре пустых узла у каждого
                // устройства только мешали искать нужное.
                static const Table kTabs[4] = {TBL_COIL, TBL_DISCRETE, TBL_INPUT, TBL_HOLDING};
                for (Table t : kTabs) {
                    bool exists = false;
                    {
                        std::lock_guard dg(d->mtx);
                        exists = d->sheetExists(t);
                    }
                    if (!exists) continue;
                    Selection ts = ds;
                    ts.kind = SEL_TABLE;
                    ts.table = t;
                    const uint32_t n = d->definedCount(t);
                    std::wstring tc = fmt(L"%s — %u", toW(tableName(t)).c_str(), n);
                    HTREEITEM ht = treeAdd(g_tree, hd, tc, ts,
                                           SlaveDevice::isBitTable(t) ? TVI_BIT : TVI_REG);
                    if (prev.kind == SEL_TABLE && prev.deviceId == d->id && prev.table == t)
                        restore = ht;
                }
                // Точки МЭК показываем, только если они есть или канал на них
                // настроен: у обычного модбасовского устройства лишнего узла в
                // дереве быть не должно.
                size_t iecCount = 0;
                {
                    std::lock_guard dg(d->mtx);
                    iecCount = d->iecPoints.size();
                }
                if (iecCount || link.protocol == PROTO_IEC104 || link.protocol == PROTO_IEC101) {
                    Selection is = ds;
                    is.kind = SEL_IECPOINTS;
                    std::wstring ic = fmt(L"Точки МЭК — %u", unsigned(iecCount));
                    HTREEITEM hi = treeAdd(g_tree, hd, ic, is, TVI_REG);
                    if (prev.kind == SEL_IECPOINTS && prev.deviceId == d->id) restore = hi;
                }
                size_t mbCount = 0;
                {
                    std::lock_guard dg(d->mtx);
                    mbCount = d->mbusRecords.size();
                }
                if (mbCount || link.protocol == PROTO_MBUS) {
                    Selection ms = ds;
                    ms.kind = SEL_MBUSRECORDS;
                    std::wstring mc = fmt(L"Записи M-Bus — %u", unsigned(mbCount));
                    HTREEITEM hm = treeAdd(g_tree, hd, mc, ms, TVI_REG);
                    if (prev.kind == SEL_MBUSRECORDS && prev.deviceId == d->id) restore = hm;
                }
                // Объекты BACnet — так же: узел виден, если они есть или канал
                // на BACnet настроен.
                size_t bacCount = 0;
                {
                    std::lock_guard dg(d->mtx);
                    bacCount = d->bacObjects.size();
                }
                if (bacCount || link.protocol == PROTO_BACNET) {
                    Selection bs = ds;
                    bs.kind = SEL_BACOBJECTS;
                    std::wstring bc = fmt(L"Объекты BACnet — %u", unsigned(bacCount));
                    HTREEITEM hb = treeAdd(g_tree, hd, bc, bs, TVI_REG);
                    if (prev.kind == SEL_BACOBJECTS && prev.deviceId == d->id) restore = hb;
                }
                size_t eipCount = 0;
                {
                    std::lock_guard dg(d->mtx);
                    eipCount = d->eipPoints.size();
                }
                if (eipCount || link.protocol == PROTO_EIP) {
                    Selection es = ds;
                    es.kind = SEL_EIPPOINTS;
                    std::wstring ec = fmt(L"Точки EtherNet/IP — %u", unsigned(eipCount));
                    HTREEITEM he = treeAdd(g_tree, hd, ec, es, TVI_REG);
                    if (prev.kind == SEL_EIPPOINTS && prev.deviceId == d->id) restore = he;
                }
                if (firstBuild || wasExpanded(ds)) TreeView_Expand(g_tree, hd, TVE_EXPAND);
            }
        } else {
            for (const auto& p : a.proj.polls) {
                if (p.linkId != link.id) continue;
                Selection ps;
                ps.kind = SEL_POLL;
                ps.linkId = link.id;
                ps.pollId = p.id;
                std::wstring pc = fmt(L"%s — Unit %u, FC%02u, адрес %u x%u, %u мс%s",
                                      toW(p.name).c_str(), unsigned(p.unitId), unsigned(p.fc),
                                      unsigned(p.address), unsigned(p.quantity),
                                      unsigned(p.periodMs), p.enabled ? L"" : L" (выкл.)");
                HTREEITEM hp = treeAdd(g_tree, hl, pc, ps, TVI_POLL);
                if (prev.kind == SEL_POLL && prev.pollId == p.id) restore = hp;
            }
            for (const auto& wd : a.proj.writes) {
                if (wd.linkId != link.id) continue;
                Selection wsel;
                wsel.kind = SEL_WRITE;
                wsel.linkId = link.id;
                wsel.writeId = wd.id;
                std::wstring wc = fmt(L"%s — Unit %u, FC%02u, адрес %u x%u, %s%s",
                                      toW(wd.name).c_str(), unsigned(wd.unitId), unsigned(wd.fc),
                                      unsigned(wd.address), unsigned(wd.effectiveQuantity()),
                                      wd.periodic ? fmt(L"каждые %u мс", unsigned(wd.periodMs)).c_str()
                                                  : L"по команде",
                                      wd.enabled ? L"" : L" (выкл.)");
                HTREEITEM hw = treeAdd(g_tree, hl, wc, wsel, TVI_WRITE);
                if (prev.kind == SEL_WRITE && prev.writeId == wd.id) restore = hw;
            }
        }
        if (g_treeFirstBuild || wasExpanded(ls)) TreeView_Expand(g_tree, hl, TVE_EXPAND);
    }
    TreeView_Expand(g_tree, root, TVE_EXPAND);
    g_treeFirstBuild = false;
    g_treeUpdating = false;

    if (restore) TreeView_SelectItem(g_tree, restore);
    else if (root) TreeView_SelectItem(g_tree, root);
}

void treeSelect(const Selection& s) {
    App::get().sel = s;
    gridRefresh(true);
    propsRefresh();
    updateMenuState();
}

// Своя отрисовка узла дерева (§4.5): подложка радиус 4 (sel / selInactive /
// rowHover), пилюля accent 3×12 (остаётся и без фокуса), шеврон 8 px,
// значок, точка состояния канала, текст с многоточием.
static LRESULT treeCustomDraw(NMTVCUSTOMDRAW* cd) {
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;

    HDC dc = cd->nmcd.hdc;
    auto* hi = reinterpret_cast<HTREEITEM>(cd->nmcd.dwItemSpec);
    RECT row{};
    if (!TreeView_GetItemRect(g_tree, hi, &row, FALSE)) return CDRF_SKIPDEFAULT;
    RECT cl;
    GetClientRect(g_tree, &cl);
    row.left = cl.left;
    row.right = cl.right;

    wchar_t buf[512] = {0};
    TVITEMW it{};
    it.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_STATE | TVIF_PARAM;
    it.hItem = hi;
    it.stateMask = TVIS_SELECTED | TVIS_EXPANDED;
    it.pszText = buf;
    it.cchTextMax = 511;
    TreeView_GetItem(g_tree, &it);

    const Palette& p = palette();
    const bool sel = (it.state & TVIS_SELECTED) != 0;
    const bool hot = (cd->nmcd.uItemState & CDIS_HOT) != 0;
    const bool focus = GetFocus() == g_tree;
    const int cy = (row.top + row.bottom) / 2;

    fillRect(dc, row, p.surface);
    COLORREF rowBg = p.surface;
    if (sel)      rowBg = focus ? (hot ? p.selHover : p.sel) : p.selInactive;
    else if (hot) rowBg = p.rowHover;
    RECT plate = {row.left, row.top + dpiScale(2), row.right - dpiScale(4), row.bottom - dpiScale(2)};
    if (rowBg != p.surface) aaRoundRect(dc, plate, float(dpiScale(4)), rowBg);
    if (p.highContrast && hot && !sel) frameRect(dc, plate, p.accent, 1);
    if (sel) {
        const int ph = dpiScale(12);
        RECT pill = {row.left, cy - ph / 2, row.left + dpiScale(3), cy - ph / 2 + ph};
        aaRoundRect(dc, pill, dpiScale(3) / 2.0f, p.accent);
    }

    // Кнопка уровня L — [20L, 20L+20), значок — 20L+20, текст — 20L+44
    // (раскладка самого TreeView, поэтому щелчок по шеврону работает как прежде).
    const int ind = dpiScale(20);
    const int x0 = cd->iLevel * ind;
    if (TreeView_GetChild(g_tree, hi))
        aaChevron(dc, x0 + ind / 2, cy, (it.state & TVIS_EXPANDED) != 0, p.textMuted);

    int isz = dpiScale(16);
    const int ix = x0 + ind;
    if (HIMAGELIST il = TreeView_GetImageList(g_tree, TVSIL_NORMAL)) {
        int iw = 0, ih = 0;
        if (ImageList_GetIconSize(il, &iw, &ih)) isz = iw;
        ImageList_Draw(il, it.iImage, dc, ix, cy - isz / 2, ILD_TRANSPARENT);
    }
    // Точка состояния канала 7 px в правом нижнем углу значка, с кольцом
    // цвета фона строки — так она отделена от линий значка.
    const size_t idx = size_t(it.lParam);
    if (idx < g_treeSel.size() && g_treeSel[idx].kind == SEL_LINK) {
        COLORREF c;
        bool ring;
        linkDotLook(linkDotState(g_treeSel[idx].linkId), c, ring);
        const int iy = cy - isz / 2;
        const int d = std::max(5, isz * 7 / 16), halo = d + std::max(2, isz * 4 / 16);
        const int dcx = ix + isz * 27 / 32, dcy = iy + isz * 27 / 32;   // центр 13.5 из 16
        RECT hr = {dcx - halo / 2, dcy - halo / 2, dcx - halo / 2 + halo, dcy - halo / 2 + halo};
        aaRoundRect(dc, hr, halo / 2.0f, rowBg);
        RECT dr = {dcx - d / 2, dcy - d / 2, dcx - d / 2 + d, dcy - d / 2 + d};
        if (ring) aaRoundRect(dc, dr, d / 2.0f, rowBg, c, 1.5f * dpiScale(100) / 100.0f);
        else      aaRoundRect(dc, dr, d / 2.0f, c);
    }

    RECT tr = {ix + isz + dpiScale(8), row.top, row.right - dpiScale(12), row.bottom};
    COLORREF fg = std::wcsstr(buf, L"(выкл.)") ? p.textMuted : p.text;
    if (p.highContrast && sel) fg = GetSysColor(focus ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);
    HFONT f = reinterpret_cast<HFONT>(SendMessageW(g_tree, WM_GETFONT, 0, 0));
    HGDIOBJ of = SelectObject(dc, f ? f : uiFont());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    DrawTextW(dc, buf, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | DT_LEFT);
    SelectObject(dc, of);
    return CDRF_SKIPDEFAULT;
}

static LRESULT CALLBACK treeHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: {
        // Окно дерева сдвинуто на 4 px внутрь карточки (§3): подложки строк
        // вписаны в карточку с отступом, как в макете.
        RECT rc;
        GetClientRect(h, &rc);
        const int off = dpiScale(4);
        if (g_tree)
            SetWindowPos(g_tree, nullptr, off, off, std::max(0, int(rc.right) - off),
                         std::max(0, int(rc.bottom) - off), SWP_NOZORDER);
        return 0;
    }
    case WM_ERASEBKGND:
        eraseSurface(h, HDC(w));
        return 1;
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->hwndFrom == g_tree) {
            if (nm->code == NM_CUSTOMDRAW)
                return treeCustomDraw(reinterpret_cast<NMTVCUSTOMDRAW*>(l));
            if (nm->code == TVN_SELCHANGEDW && !g_treeUpdating) {
                auto* tv = reinterpret_cast<NMTREEVIEWW*>(l);
                const size_t idx = size_t(tv->itemNew.lParam);
                if (idx < g_treeSel.size()) treeSelect(g_treeSel[idx]);
                return 0;
            }
            if (nm->code == NM_DBLCLK) {
                cmdEditSelected();
                return 1;
            }
            if (nm->code == NM_RCLICK) {
                POINT p;
                GetCursorPos(&p);
                POINT c = p;
                ScreenToClient(g_tree, &c);
                TVHITTESTINFO ht{};
                ht.pt = c;
                HTREEITEM it = TreeView_HitTest(g_tree, &ht);
                if (it) TreeView_SelectItem(g_tree, it);
                HMENU menu = CreatePopupMenu();
                App& a = App::get();
                if (a.sel.kind == SEL_LINK || a.sel.kind == SEL_DEVICE ||
                    a.sel.kind == SEL_POLL || a.sel.kind == SEL_TABLE ||
                    a.sel.kind == SEL_WRITE) {
                    AppendMenuW(menu, MF_STRING, IDM_RUN_START, L"Запустить канал");
                    AppendMenuW(menu, MF_STRING, IDM_RUN_STOP, L"Остановить канал");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                }
                AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDLINK, L"Добавить канал…");
                if (a.sel.kind >= SEL_LINK) {
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDDEVICE, L"Добавить устройство…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDPOLL, L"Добавить опрос…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDWRITE, L"Добавить запись…");
                }
                if (a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) {
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDBLOCK, L"Добавить блок регистров…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SIM, L"Симуляция значений…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_FAULT, L"Инжектор отказов…");
                }
                if (a.sel.kind == SEL_WRITE)
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Отправить сейчас\tF9");
                if (a.sel.kind == SEL_POLL)
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_WRITE, L"Разовая запись…");
                if (a.sel.kind >= SEL_LINK) {
                    bool mbp = false;
                    {
                        std::lock_guard g(a.proj.cfgMtx);
                        const LinkConfig* lc = a.proj.findLink(a.sel.linkId);
                        mbp = lc && lc->kind == LINK_MBPLUS;
                    }
                    if (mbp) AppendMenuW(menu, MF_STRING, IDM_RUN_MBPSCAN, L"Поиск узлов Modbus Plus…");
                }
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, IDM_EDIT_PROPERTIES, L"Свойства…");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_DELETE, L"Удалить");
                const int cmd = int(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                   p.x, p.y, 0, h, nullptr));
                DestroyMenu(menu);
                if (cmd) PostMessageW(App::get().hMain, WM_COMMAND, WPARAM(cmd), 0);
                return 1;
            }
        }
        break;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createTreePanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = treeHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVTreePanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_treeHost = CreateWindowExW(0, L"MBVTreePanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                 0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);
    // Как в Проводнике: без пунктирных линий, выделение на всю строку. Узлы
    // рисуем сами (NM_CUSTOMDRAW): шевроны видны всегда, длинные подписи — с
    // многоточием, горизонтальной прокрутки нет. TVS_TRACKSELECT даёт CDIS_HOT.
    // Рамку не ставим — карточку с тонкой рамкой рисует док.
    g_tree = CreateWindowExW(0, WC_TREEVIEWW, L"",
                             WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS | TVS_LINESATROOT |
                             TVS_SHOWSELALWAYS | TVS_INFOTIP | TVS_FULLROWSELECT |
                             TVS_NOHSCROLL | TVS_TRACKSELECT | TVS_NONEVENHEIGHT,
                             0, 0, 10, 10, g_treeHost, HMENU(INT_PTR(600)), a.hInst, nullptr);
    TreeView_SetExtendedStyle(g_tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    themeExplorer(g_tree);
    noFadeInstall(g_tree);
    if (HIMAGELIST il = loadIconStrip(IDR_TREE16, IDR_TREE32, 16, 32))
        TreeView_SetImageList(g_tree, il, TVSIL_NORMAL);
    applyFont(g_tree);
    TreeView_SetBkColor(g_tree, palette().surface);
    TreeView_SetTextColor(g_tree, palette().text);
    // Строка 28, отступ уровня 20 (§3).
    TreeView_SetItemHeight(g_tree, dpiScale(28));
    TreeView_SetIndent(g_tree, dpiScale(20));
    return g_treeHost;
}

// ===========================================================================
//                             Таблица данных
// ===========================================================================
struct GridRow {
    uint32_t addr = 0;
    int      regs = 1;
    // Номер бита внутри слова: -1 — обычная строка значения, 0…15 — строка
    // одного бита разложенного слова. Разложение — чисто экранная вещь: в
    // модели по-прежнему один регистр, а биты — способ на него посмотреть и
    // по одному его править.
    int      bit  = -1;
    // Вид значения в строке окна опроса и определения записи. У листа
    // устройства вид хранится в самом устройстве (CellMeta) и сюда не
    // копируется.
    Format    fmt = FMT_UNSIGNED;
    ByteOrder ord = BO_BIG;
};

// Какие слова сейчас разложены на биты: ключ — устройство, таблица и адрес.
// Состояние экранное, в проект не пишется: развернул, посмотрел, свернул.
// У окна опроса на месте номера устройства стоит номер опроса со знаком
// минус — так ключи листов и опросов не пересекаются.
static std::set<uint64_t> g_bitRows;

static uint64_t expandKey(int deviceId, Table t, uint32_t addr) {
    return (uint64_t(uint32_t(deviceId)) << 32) | (uint64_t(t) << 16) | addr;
}
static bool isExpanded(int deviceId, Table t, uint32_t addr) {
    return g_bitRows.count(expandKey(deviceId, t, addr)) != 0;
}

static HWND g_gridHost = nullptr, g_grid = nullptr, g_gridLabel = nullptr;
static HWND g_cbFormat = nullptr, g_cbOrder = nullptr;
static std::vector<GridRow> g_rows;
static std::vector<std::wstring> g_cache;      // тексты текущего запроса LVN_GETDISPINFO
static Selection g_gridSel;

// Правка значения прямо в ячейке: один EDIT, который переносится на нужную
// строку. Так значение slave-регистра и значение определения записи меняются
// одинаково — набрал и нажал Enter, без модального диалога.
static HWND g_gridEdit = nullptr;
static int  g_editRow = -1;
static int  g_editLogicalCol = 1;   // GC_VALUE или GC_COMMENT
static WNDPROC g_editPrevProc = nullptr;

// Сколько миллисекунд строка подсвечивается после записи мастером.
static const uint64_t kWriteHighlightMs = 2000;
// Состав объявленных адресов устройства на момент последней сборки строк.
static uint64_t g_gridDefineSeq = 0;

enum { GRID_ID = 610, CB_FORMAT_ID = 611, CB_ORDER_ID = 612, GRID_EDIT_ID = 613 };

// Колонки зависят от того, что выбрано, и часть из них пользователь может
// убрать. Поэтому номер колонки на экране и её смысл — разные вещи: смысл
// хранится в g_gridCols, а в таблицу колонки всегда вставляются подряд.
enum GridCol { GC_ADDR = 0, GC_VALUE, GC_HEX, GC_TYPE, GC_COMMENT, GC_EXTRA, GC_WRITTEN,
               GC_QUALITY, GC_TIME };

static std::vector<int> g_gridCols;

// Смысл колонки по её номеру на экране.
static int gridColAt(int display) {
    return (display >= 0 && size_t(display) < g_gridCols.size()) ? g_gridCols[size_t(display)] : -1;
}
// Номер колонки на экране по её смыслу; -1 — колонка скрыта.
static int gridColIndex(int logical) {
    for (size_t i = 0; i < g_gridCols.size(); ++i)
        if (g_gridCols[i] == logical) return int(i);
    return -1;
}

// Время точки для колонки «Время»: «ЧЧ:ММ:СС», а если метка от устройства —
// со звёздочкой, чтобы было видно, что это не наши часы.
static std::wstring stampText(uint64_t wallUs, TimeSource src) {
    if (!wallUs) return L"—";
    std::wstring s = toW(wallClockString(wallUs));
    if (src == TS_DEVICE) s += L" *";
    return s;
}

// Опрос читает регистры (функции 03 и 04): только у таких значений есть тип,
// порядок байт и биты слова.
static bool pollHasWords(const PollDef& p) {
    return p.fc == FC_READ_HOLDING || p.fc == FC_READ_INPUT;
}

// Ключ разложенных слов определения записи. У окна опроса он — минус номер
// опроса; запись берёт отдельный диапазон отрицательных номеров, чтобы опрос и
// запись с одним номером не делили состояние.
static int writeBitsOwner(int writeId) { return -(0x40000000 + writeId); }

// Собрать список строк для текущего выбора.
static void gridBuildRows() {
    App& a = App::get();
    g_rows.clear();
    g_gridSel = a.sel;

    std::lock_guard g(a.proj.cfgMtx);

    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        const Table t = (a.sel.kind == SEL_TABLE) ? a.sel.table : TBL_HOLDING;
        g_gridSel.table = t;
        std::lock_guard dg(d->mtx);
        const bool bits = SlaveDevice::isBitTable(t);
        // Строка — это значение, а не адрес: float32 занимает два адреса и
        // стоит одной строкой, а соседний счётчик рядом с ним — своей. Длину
        // берём у самого значения, поэтому в одном листе спокойно живут разные
        // типы.
        for (uint32_t addr = 0; addr < 65536;) {
            const uint16_t x = uint16_t(addr);
            const bool here = bits ? d->bits(t).defined(x) : d->regs(t).defined(x);
            if (!here) { ++addr; continue; }
            const int span = d->cellSpan(t, x);
            g_rows.push_back({addr, span, -1});
            // Разложенное слово: под ним — шестнадцать строк его битов.
            if (!bits && span == 1 && isExpanded(d->id, t, addr))
                for (int b = 0; b < 16; ++b) g_rows.push_back({addr, 1, b});
            addr += uint32_t(span > 0 ? span : 1);
        }
    } else if (a.sel.kind == SEL_IECPOINTS) {
        // Строка на точку; в addr лежит её номер в списке, а не адрес: адреса
        // IOA разрежены, и искать по ним на каждой отрисовке было бы дорого.
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        for (uint32_t i = 0; i < uint32_t(d->iecPoints.size()); ++i)
            g_rows.push_back({i, 1});
    } else if (a.sel.kind == SEL_BACOBJECTS) {
        // Строка на объект; в addr — его номер в списке: адрес объекта BACnet
        // (тип и номер) в строку таблицы не ложится.
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        for (uint32_t i = 0; i < uint32_t(d->bacObjects.size()); ++i)
            g_rows.push_back({i, 1, -1});
    } else if (a.sel.kind == SEL_EIPPOINTS) {
        // Строка на точку; в addr — её номер в списке: у EtherNet/IP адрес
        // точки — это путь CIP, и в столбец «адрес» он не укладывается.
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        for (uint32_t i = 0; i < uint32_t(d->eipPoints.size()); ++i)
            g_rows.push_back({i, 1, -1});
    } else if (a.sel.kind == SEL_MBUSRECORDS) {
        // Строка на запись, в addr — её номер: у M-Bus порядок записей и есть
        // их адрес в телеграмме.
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        for (uint32_t i = 0; i < uint32_t(d->mbusRecords.size()); ++i)
            g_rows.push_back({i, 1});
    } else if (a.sel.kind == SEL_POLL) {
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        const PollDef& p = a.proj.polls[size_t(idx)];
        g_gridSel.table = p.table();
        // Строка — значение со своим видом, как на листе устройства: раскладку
        // на значения считает само определение опроса.
        const bool words = pollHasWords(p);
        for (const PollDef::Row& r : p.layout()) {
            GridRow gr;
            gr.addr = r.addr;
            gr.regs = r.span;
            gr.fmt  = r.format;
            gr.ord  = r.order;
            g_rows.push_back(gr);
            if (words && r.span == 1 && isExpanded(-p.id, p.table(), r.addr)) {
                for (int b = 0; b < 16; ++b) {
                    GridRow br = gr;
                    br.bit = b;
                    g_rows.push_back(br);
                }
            }
        }
    } else if (a.sel.kind == SEL_WRITE) {
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return;
        const WriteDef& w = a.proj.writes[size_t(idx)];
        g_gridSel.table = w.table();
        // То же, что в окне опроса: строка — значение со своим видом, слово
        // можно разложить на шестнадцать строк битов.
        const bool words = w.hasWords();
        for (const PollDef::Row& r : w.layout()) {
            GridRow gr;
            gr.addr = r.addr;
            gr.regs = r.span;
            gr.fmt  = r.format;
            gr.ord  = r.order;
            g_rows.push_back(gr);
            if (words && r.span == 1 && isExpanded(writeBitsOwner(w.id), w.table(), r.addr)) {
                for (int b = 0; b < 16; ++b) {
                    GridRow br = gr;
                    br.bit = b;
                    g_rows.push_back(br);
                }
            }
        }
    }
}

// Состав объявленных адресов выбранного устройства. Мастер может записать в
// адрес, которого в таблице ещё не было, — по изменению этого числа строки
// пересобираются, и новый адрес появляется сам.
static uint64_t currentDefineSeq() {
    App& a = App::get();
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE &&
        a.sel.kind != SEL_IECPOINTS && a.sel.kind != SEL_MBUSRECORDS &&
        a.sel.kind != SEL_BACOBJECTS && a.sel.kind != SEL_EIPPOINTS) return 0;
    std::lock_guard g(a.proj.cfgMtx);
    SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
    if (!d) return 0;
    std::lock_guard dg(d->mtx);
    return d->defineSeq;
}

static void gridSetColumnsRaw();

// Колонки и подгонка последней до края (не уже её исходной ширины).
static void gridSetColumns() {
    gridSetColumnsRaw();
    // Нижняя граница — исходная ширина, но не больше 120 px: иначе при
    // вертикальной прокрутке «Комментарий» (220) выталкивал бы горизонтальную.
    const int n = int(g_gridCols.size());
    g_lkGrid.lastMinW = n > 0 ? std::min(ListView_GetColumnWidth(g_grid, n - 1), dpiScale(120)) : 0;
    listFitLastColumn(g_grid, &g_lkGrid);
}

static void gridSetColumnsRaw() {
    App& a = App::get();
    while (ListView_DeleteColumn(g_grid, 0)) {}
    g_gridCols.clear();
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    // Числовые колонки (значение, hex) выравниваем вправо — так разряды
    // стоят друг под другом; первую колонку список всегда прижимает влево.
    auto add = [&](int logical, const wchar_t* t, int w, bool right = false) {
        const int i = int(g_gridCols.size());
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
        c.fmt = right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.iSubItem = i;
        c.pszText = const_cast<wchar_t*>(t);
        c.cx = dpiScale(w);
        ListView_InsertColumn(g_grid, i, &c);
        g_gridCols.push_back(logical);
    };
    // Ширины подобраны так, чтобы при показанных колонках качества и времени
    // таблица целиком помещалась в панель обычного размера: иначе значение
    // уезжало бы за край и его пришлось бы искать прокруткой.
    const bool mbus = (a.sel.kind == SEL_MBUSRECORDS);
    const bool bacn = (a.sel.kind == SEL_BACOBJECTS);
    const bool enip = (a.sel.kind == SEL_EIPPOINTS);
    add(GC_ADDR,  bacn ? L"Объект" : enip ? L"Точка" : mbus ? L"№" : L"Адрес",
        bacn ? 80 : enip ? 120 : mbus ? 40 : 70);
    const bool numeric = !(mbus || bacn || enip || a.sel.kind == SEL_IECPOINTS);
    add(GC_VALUE, L"Значение", (mbus || bacn || enip) ? 190 : 110, numeric);
    add(GC_HEX,   bacn ? L"Приоритет" : enip ? L"Тип" : mbus ? L"На линии" : L"Hex",
        bacn ? 80 : enip ? 70 : mbus ? 110 : 80, numeric);
    // Качество показывается там, где оно что-то значит: у опроса и у
    // определения записи, где обмен может не удаться. В таблице эмулируемого
    // устройства данные наши собственные и качество у них всегда хорошее —
    // колонка из одинаковых ячеек только занимала бы место.
    bool quality = a.showQuality;
    switch (a.sel.kind) {
    case SEL_IECPOINTS:
        // У точек МЭК свой набор: адрес объекта, значение, тип, качество и
        // метка времени. Качество и время здесь не роскошь — их передаёт сам
        // протокол, и без них половина смысла теряется.
        add(GC_EXTRA,    L"Тип объекта", 190);
        add(GC_WRITTEN,  L"Привязка", 120);
        add(GC_QUALITY,  L"Качество", 110);
        add(GC_TIME,     L"Время", 100);
        return;
    case SEL_BACOBJECTS:
        // У объекта BACnet свой набор: что это за объект, значение с единицами,
        // флаги состояния, привязка к Modbus и время последнего обновления.
        add(GC_EXTRA,    L"Объект", 190);
        add(GC_WRITTEN,  L"Привязка", 110);
        add(GC_QUALITY,  L"Состояние", 130);
        add(GC_TIME,     L"Время", 100);
        return;
    case SEL_EIPPOINTS:
        // Чем точка адресуется, привязка к Modbus, что с нею в последний раз
        // стало и когда. Качество здесь — это ответ прибора: статус CIP.
        add(GC_EXTRA,    L"Адрес CIP", 210);
        add(GC_WRITTEN,  L"Привязка", 110);
        add(GC_QUALITY,  L"Состояние", 130);
        add(GC_TIME,     L"Время", 100);
        return;
    case SEL_MBUSRECORDS:
        // Величина с единицей, архив и тариф, привязка, качество и время.
        // «На линии» — байты данных записи ровно такими, какими они уходят
        // или пришли: по ним сверяют с монитором.
        add(GC_EXTRA,    L"Величина", 230);
        add(GC_WRITTEN,  L"Привязка", 110);
        add(GC_QUALITY,  L"Качество", 110);
        add(GC_TIME,     L"Время", 100);
        return;
    case SEL_POLL:
        // Тип — у каждого значения свой, как на листе устройства.
        if (!SlaveDevice::isBitTable(g_gridSel.table)) add(GC_TYPE, L"Тип", 150);
        add(GC_EXTRA, L"Статус", 130);
        break;
    case SEL_WRITE:
        // Тип — у каждого значения свой, как в окне опроса.
        if (!SlaveDevice::isBitTable(g_gridSel.table)) add(GC_TYPE, L"Тип", 150);
        add(GC_EXTRA, L"Состояние", 180);
        break;
    default:
        // Узел проекта или канала: таблицы у него нет, и колонки листа
        // устройства («Симуляция», «Запись мастера») здесь ни о чём.
        if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return;
        // Тип и комментарий — свойства самого регистра, а не окна: у каждого
        // значения они свои, и без этих колонок лист с разнотипными
        // регистрами не прочитать.
        if (!SlaveDevice::isBitTable(g_gridSel.table)) add(GC_TYPE, L"Тип", 150);
        add(GC_EXTRA, L"Симуляция", 110);
        // Только для slave: когда и чем мастер записал этот адрес.
        add(GC_WRITTEN, L"Запись мастера", 110);
        quality = false;
        break;
    }
    // Качество и время — последними и скрываемыми: в чистом Modbus они меняются
    // редко, а вот в 104 и DNP3 без них не разобраться.
    if (quality)    add(GC_QUALITY, L"Качество", 110);
    if (a.showTime) add(GC_TIME,    L"Время", 100);
    // Комментарий — последним: это самая длинная и самая «свободная» колонка,
    // и в конце строки она ничего не отодвигает.
    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_POLL ||
        a.sel.kind == SEL_WRITE)
        add(GC_COMMENT, L"Комментарий", 220);
}

static std::wstring gridCellText(int row, int display);   // определена ниже
static void gridSyncTypeCombo();

void gridRefresh(bool structureChanged) {
    if (!g_grid) return;
    App& a = App::get();

    std::wstring caption = L"Ничего не выбрано";
    switch (a.sel.kind) {
    case SEL_IECPOINTS: {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            std::lock_guard dg(d->mtx);
            caption = fmt(L"%s — точки МЭК 60870-5, общий адрес %u, точек %u",
                          toW(d->name).c_str(), unsigned(d->iecCommonAddress),
                          unsigned(d->iecPoints.size()));
        }
        break;
    }
    case SEL_BACOBJECTS: {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const LinkConfig* lc = a.proj.findLink(d->linkId);
            const bool master = lc && lc->role == ROLE_MASTER;
            std::lock_guard dg(d->mtx);
            caption = fmt(L"%s — BACnet, прибор %u, объектов %u", toW(d->name).c_str(),
                          unsigned(d->bacnet.instance), unsigned(d->bacObjects.size()));
            if (master) {
                caption += d->bacnet.ip.empty()
                               ? L"; адрес узнаётся по Who-Is"
                               : fmt(L"; %s:%u", toW(d->bacnet.ip).c_str(),
                                     unsigned(d->bacnet.port));
            }
        }
        break;
    }
    case SEL_EIPPOINTS: {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const LinkConfig* lc = a.proj.findLink(d->linkId);
            const bool master = lc && lc->role == ROLE_MASTER;
            std::lock_guard dg(d->mtx);
            caption = fmt(L"%s — EtherNet/IP, «%s», точек %u, сборок %u", toW(d->name).c_str(),
                          toW(d->eipnet.id.product).c_str(), unsigned(d->eipPoints.size()),
                          unsigned(d->eipAssemblies.size()));
            if (master) {
                caption += d->eipnet.identityRead ? L"; паспорт прочитан"
                                                  : L"; паспорт ещё не читали";
                if (d->eipnet.useRoute)
                    caption += fmt(L"; слот %u", unsigned(d->eipnet.slot));
            }
        }
        break;
    }
    case SEL_MBUSRECORDS: {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const LinkConfig* lc = a.proj.findLink(d->linkId);
            const bool master = lc && lc->role == ROLE_MASTER;
            std::lock_guard dg(d->mtx);
            const MbusIdent& m = d->mbus;
            if (!master) {
                caption = fmt(L"%s — M-Bus, адрес %u, № %08u, %s, в.%u, %s, записей %u",
                              toW(d->name).c_str(), unsigned(d->unitId), unsigned(m.id),
                              toW(m.man).c_str(), unsigned(m.version),
                              toW(mbus::mediumName(m.medium)).c_str(),
                              unsigned(d->mbusRecords.size()));
            } else {
                // У мастера важнее то, что прибор сказал о себе сам.
                caption = m.secondary ? fmt(L"%s — опрос по вторичному № %08u",
                                            toW(d->name).c_str(), unsigned(m.id))
                                      : fmt(L"%s — опрос по адресу %u", toW(d->name).c_str(),
                                            unsigned(d->unitId));
                if (m.lastValid)
                    caption += fmt(L"; прибор: № %08u, %s, в.%u, %s, доступ %u, состояние %02Xh",
                                   unsigned(m.last.id), toW(mbus::manDecode(m.last.man)).c_str(),
                                   unsigned(m.last.version),
                                   toW(mbus::mediumName(m.last.medium)).c_str(),
                                   unsigned(m.last.access), unsigned(m.last.status));
                else
                    caption += L"; ответа ещё не было";
            }
        }
        break;
    }
    case SEL_TABLE:
    case SEL_DEVICE: {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const Table t = (a.sel.kind == SEL_TABLE) ? a.sel.table : TBL_HOLDING;
            caption = fmt(L"%s (Unit %u) — %s", toW(d->name).c_str(), unsigned(d->unitId),
                          toW(tableName(t)).c_str());
        }
        break;
    }
    case SEL_POLL: {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx >= 0) {
            const PollDef& p = a.proj.polls[size_t(idx)];
            caption = fmt(L"%s — Unit %u, %s", toW(p.name).c_str(), unsigned(p.unitId),
                          toW(fcName(p.fc)).c_str());
        }
        break;
    }
    case SEL_WRITE: {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx >= 0) {
            const WriteDef& wd = a.proj.writes[size_t(idx)];
            caption = fmt(L"%s — Unit %u, %s%s", toW(wd.name).c_str(), unsigned(wd.unitId),
                          toW(fcName(wd.fc)).c_str(),
                          wd.periodic ? fmt(L", каждые %u мс", unsigned(wd.periodMs)).c_str()
                                      : L", по команде");
        }
        break;
    }
    default:
        break;
    }
    static std::wstring s_lastCaption;
    if (caption != s_lastCaption) {
        s_lastCaption = caption;
        SetWindowTextW(g_gridLabel, caption.c_str());
        InvalidateRect(g_gridLabel, nullptr, FALSE);     // SS_OWNERDRAW: рисуем сами
    }

    static std::wstring s_visSig;
    static Selection s_shownSel;
    if (structureChanged) {
        gridEditCancel();
        gridBuildRows();
        gridSetColumns();
        g_gridDefineSeq = currentDefineSeq();
        const int n = int(g_rows.size());
        ListView_SetItemCountEx(g_grid, n, LVSICF_NOSCROLL);
        // Другой узел дерева — таблица с начала. Тот же узел (сменили формат,
        // правили блоки) — позиция прежняя, но не за концом: если строк стало
        // меньше, чем было прокручено, окно показывало бы пустоту.
        const Selection& s = a.sel;
        const bool sameNode = s.kind == s_shownSel.kind && s.linkId == s_shownSel.linkId &&
                              s.deviceId == s_shownSel.deviceId && s.pollId == s_shownSel.pollId &&
                              s.writeId == s_shownSel.writeId && s.table == s_shownSel.table;
        s_shownSel = s;
        if (n > 0) {
            if (!sameNode)
                ListView_EnsureVisible(g_grid, 0, FALSE);
            else if (ListView_GetTopIndex(g_grid) + ListView_GetCountPerPage(g_grid) > n)
                ListView_EnsureVisible(g_grid, n - 1, FALSE);
        }
        listFitLastColumn(g_grid, &g_lkGrid);     // вертикальная прокрутка могла появиться
        listUpdateHot(g_grid, &g_lkGrid);         // под мышью теперь другая строка
        // Другой узел — выделение прежнего к нему не относится.
        if (!sameNode) ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        gridSyncTypeCombo();                    // в шапке — вид текущей строки или опроса
        s_visSig.clear();                       // структура сменилась — перерисовать целиком
        if (HWND hh = ListView_GetHeader(g_grid)) InvalidateRect(hh, nullptr, FALSE);
        InvalidateRect(g_grid, nullptr, FALSE);
        return;
    }

    // Периодический тик (5 раз/с): раньше здесь был безусловный InvalidateRect
    // всей таблицы, а она рисуется через NM_CUSTOMDRAW по каждой строке — отсюда
    // постоянная нагрузка и ощущение, что программа «потяжелела». Теперь считаем
    // лёгкую сигнатуру только видимых строк и перерисовываем их, лишь когда
    // отображаемое значение изменилось.
    const int total = int(g_rows.size());
    if (total <= 0) { s_visSig.clear(); return; }
    int top = ListView_GetTopIndex(g_grid);
    if (top < 0) top = 0;
    int last = top + ListView_GetCountPerPage(g_grid) + 1;
    if (last > total) last = total;
    HWND hHdr = ListView_GetHeader(g_grid);
    const int cols = hHdr ? Header_GetItemCount(hHdr) : 1;
    std::wstring sig;
    sig.reserve(size_t(last > top ? last - top : 0) * 32);
    for (int r = top; r < last; ++r) {
        for (int c = 0; c < cols; ++c) { sig += gridCellText(r, c); sig.push_back(L'\x1f'); }
        sig.push_back(L'\n');
    }
    // Затухание свежей записи мастера: шаг 0…7 каждой свежей отметки входит в
    // сигнатуру — строки перерисуются сами на тике 5 Гц, без своего таймера.
    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        std::vector<WriteMark> fresh;
        const uint64_t now = nowMillis();
        {
            std::lock_guard g(a.proj.cfgMtx);
            if (SlaveDevice* d = a.proj.findDevice(a.sel.deviceId)) {
                std::lock_guard dg(d->mtx);
                fresh = d->writeMarks.freshMarks(g_gridSel.table, now, kWriteHighlightMs);
            }
        }
        for (const WriteMark& m : fresh) {
            const uint64_t age = now > m.atMs ? now - m.atMs : 0;
            sig += fmt(L"|%u+%u:%u", unsigned(m.addr), unsigned(m.count),
                       unsigned(std::min<uint64_t>(7, age * 8 / kWriteHighlightMs)));
        }
    }
    if (sig != s_visSig) {
        s_visSig.swap(sig);
        if (last > top) {
            ListView_RedrawItems(g_grid, top, last - 1);
            UpdateWindow(g_grid);
        }
    }
}

// Текст ячейки таблицы.
static std::wstring gridCellText(int row, int display) {
    App& a = App::get();
    if (row < 0 || size_t(row) >= g_rows.size()) return L"";
    const GridRow& gr = g_rows[size_t(row)];
    const int col = gridColAt(display);

    if (a.sel.kind == SEL_IECPOINTS) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return L"";
        std::lock_guard dg(d->mtx);
        if (gr.addr >= d->iecPoints.size()) return L"";
        const IecPoint& p = d->iecPoints.at(gr.addr);

        // Значение берём так же, как его взял бы протокол: у привязанной точки
        // — из таблицы, у своей — из неё самой. Иначе в окне было бы одно, а в
        // линии другое.
        uint8_t q = p.quality;
        uint64_t ts = p.timeUs;
        const iec::Value v = iecReadValue(*d, p, q, ts);

        switch (col) {
            case GC_ADDR:  return fmt(L"%u", unsigned(p.ioa));
            case GC_VALUE: {
                std::wstring s2 = toW(v.text());
                if (!p.name.empty()) s2 += L"  (" + toW(p.name) + L")";
                return s2;
            }
            case GC_HEX:
                return (v.kind == iec::Value::V_FLOAT) ? fmt(L"%g", double(v.f))
                                                       : fmt(L"%d", v.i);
            case GC_EXTRA: {
                std::wstring s2 = toW(iec::typeName(p.type));
                if (p.acceptCommands) s2 += L", команды";
                if (!p.spontaneous)   s2 += L", без спорадической";
                if (p.group)          s2 += fmt(L", группа %u", unsigned(p.group));
                return s2;
            }
            case GC_WRITTEN: {
                if (!p.bind.enabled) return L"— своё значение —";
                const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
                std::wstring s2 = fmt(L"%s %u", shortTable[p.bind.table & 3],
                                      unsigned(p.bind.address));
                if (p.bind.scale != 1.0 || p.bind.offset != 0.0)
                    s2 += fmt(L" ×%g%+g", p.bind.scale, p.bind.offset);
                return s2;
            }
            case GC_QUALITY: return toW(iec::qualityText(q));
            // Метка точки — время эпохи, а не отсчёт от запуска программы.
            case GC_TIME:    return stampText(ts, p.bind.enabled ? TS_LOCAL : p.timeSource);
            default:         return L"";
        }
    }

    if (a.sel.kind == SEL_BACOBJECTS) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return L"";
        const LinkConfig* lc = a.proj.findLink(d->linkId);
        const bool master = lc && lc->role == ROLE_MASTER;
        std::lock_guard dg(d->mtx);
        if (gr.addr >= d->bacObjects.size()) return L"";
        const BacObject& o = d->bacObjects.at(gr.addr);

        // У эмулируемого прибора значение берётся тем же кодом, каким его
        // возьмёт ответ на ReadProperty; у клиента показывается то, что
        // прочитано у прибора в последний раз.
        bool ok = true;
        const double pv = master ? o.value : bacPresentValue(*d, o, &ok);
        switch (col) {
            case GC_ADDR: return toW(bac::objIdText(bac::objId(o.type, o.instance)));
            case GC_VALUE: {
                if (master && !o.haveValue)
                    return o.lastError.empty() ? L"—" : L"ошибка: " + toW(o.lastError);
                std::wstring s2 = toW(bacValueText(o, pv));
                if (!o.name.empty()) s2 += L"  (" + toW(o.name) + L")";
                return s2;
            }
            case GC_HEX: {
                // Место в массиве приоритетов, которое сейчас действует: по нему
                // видно, кто держит выход — программа, система или никто.
                if (!bacIsCommandable(o)) return L"";
                const int p = bacActivePriority(o);
                return p ? fmt(L"%d", p) : L"по умолчанию";
            }
            case GC_EXTRA: {
                std::wstring s2 = toW(bacTypeText(o.type));
                if (o.outOfService) s2 += L", вне работы";
                if (!master && !o.acceptWrite && !bacIsInput(o.type)) s2 += L", только чтение";
                return s2;
            }
            case GC_WRITTEN: {
                if (!o.bind.enabled) return L"— своё значение —";
                const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
                std::wstring s2 = fmt(L"%s %u", shortTable[o.bind.table & 3],
                                      unsigned(o.bind.address));
                if (o.bind.scale != 1.0 || o.bind.offset != 0.0)
                    s2 += fmt(L" ×%g%+g", o.bind.scale, o.bind.offset);
                return s2;
            }
            case GC_QUALITY: {
                if (master && !o.haveValue) return L"не прочитано";
                std::wstring s2;
                const uint8_t f = master ? o.statusFlags
                                         : uint8_t((ok ? 0 : (1u << bac::SF_FAULT)) |
                                                   (o.outOfService ? (1u << bac::SF_OUT_OF_SERVICE) : 0));
                if (f & (1u << bac::SF_IN_ALARM))       s2 += L"тревога";
                if (f & (1u << bac::SF_FAULT))          s2 += s2.empty() ? L"неисправность" : L", неисправность";
                if (f & (1u << bac::SF_OVERRIDDEN))     s2 += s2.empty() ? L"перекрыт" : L", перекрыт";
                if (f & (1u << bac::SF_OUT_OF_SERVICE)) s2 += s2.empty() ? L"вне работы" : L", вне работы";
                if (s2.empty()) s2 = master && !o.fresh ? L"не обновлялось" : L"норма";
                return s2;
            }
            case GC_TIME: {
                uint64_t ts = master ? o.timeUs : 0;
                if (!master && o.bind.enabled)
                    if (const TagValue* t = d->tags.find(o.bind.table, o.bind.address)) ts = t->timeUs;
                return stampText(ts, TS_LOCAL);
            }
            default: return L"";
        }
    }

    if (a.sel.kind == SEL_EIPPOINTS) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return L"";
        const LinkConfig* lc = a.proj.findLink(d->linkId);
        const bool master = lc && lc->role == ROLE_MASTER;
        std::lock_guard dg(d->mtx);
        if (gr.addr >= d->eipPoints.size()) return L"";
        const EipPoint& p = d->eipPoints.at(gr.addr);
        switch (col) {
            case GC_ADDR: return toW(p.name);
            case GC_VALUE: {
                if (master && !p.haveValue)
                    return p.lastError.empty() ? L"—" : L"ошибка: " + toW(p.lastError);
                return toW(eipValueText(p, eipRead(*d, p)));
            }
            case GC_HEX: return toW(eip::typeText(p.type));
            case GC_EXTRA: {
                std::wstring s2 = toW(eipPointAddrText(p));
                if (!master && !p.writable) s2 += L", только чтение";
                return s2;
            }
            case GC_WRITTEN: {
                if (!p.bind.enabled) return L"— своё значение —";
                const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
                std::wstring s2 = fmt(L"%s %u", shortTable[p.bind.table & 3],
                                      unsigned(p.bind.address));
                if (p.bind.scale != 1.0 || p.bind.offset != 0.0)
                    s2 += fmt(L" ×%g%+g", p.bind.scale, p.bind.offset);
                return s2;
            }
            case GC_QUALITY: {
                if (!master) return L"эмуляция";
                if (!p.lastError.empty()) return toW(p.lastError);
                if (!p.haveValue) return L"не прочитано";
                return p.fresh ? L"норма" : L"не обновлялось";
            }
            case GC_TIME: {
                uint64_t ts = master ? p.timeUs : 0;
                if (!master && p.bind.enabled)
                    if (const TagValue* t = d->tags.find(p.bind.table, p.bind.address))
                        ts = t->timeUs;
                return stampText(ts, TS_LOCAL);
            }
            default: return L"";
        }
    }

    if (a.sel.kind == SEL_MBUSRECORDS) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return L"";
        const LinkConfig* lc = a.proj.findLink(d->linkId);
        const bool master = lc && lc->role == ROLE_MASTER;
        std::lock_guard dg(d->mtx);
        if (gr.addr >= d->mbusRecords.size()) return L"";
        const MbusRecord& r = d->mbusRecords.at(gr.addr);

        // У эмулируемого прибора запись собирается тем же кодом, каким её
        // соберёт ответ; у мастера показывается то, что пришло в последний раз.
        mbus::Record w;
        std::string err;
        bool have = true;
        if (master) {
            have = r.haveWire;
            if (have) w = r.lastWire;
        } else {
            have = mbusToWire(*d, r, w, err);
        }
        const mbus::VifInfo vi = mbus::vifInfo(r.vif);
        switch (col) {
            case GC_ADDR: return fmt(L"%u", unsigned(gr.addr + 1));
            case GC_VALUE: {
                if (!have) return err.empty() ? L"—" : L"ошибка: " + toW(err);
                std::wstring s2 = toW(mbus::recordValueText(w));
                if (w.kind == mbus::Record::V_NUMBER && vi.unit && *vi.unit)
                    s2 += L" " + toW(vi.unit);
                if (!r.name.empty()) s2 += L"  (" + toW(r.name) + L")";
                return s2;
            }
            case GC_HEX: {
                if (!have) return L"";
                std::wstring s2;
                const std::vector<uint8_t>& dd = w.data;
                for (size_t i = 0; i < dd.size(); ++i) s2 += fmt(i ? L" %02X" : L"%02X", dd[i]);
                if ((w.dataCode & 0x0F) == mbus::DC_VARIABLE) s2 = fmt(L"строка, %u симв.", unsigned(w.text.size()));
                return s2;
            }
            case GC_EXTRA: {
                mbus::Record shape;
                shape.vif = r.vif; shape.vife = r.vife; shape.dataCode = r.dataCode;
                shape.function = r.function; shape.storage = r.storage;
                shape.tariff = r.tariff; shape.subunit = r.subunit;
                std::wstring s2 = toW(mbus::recordName(shape));
                const std::string at = mbus::recordAttrs(shape);
                if (!at.empty()) s2 += L" [" + toW(at) + L"]";
                s2 += L", " + toW(mbus::dataCodeName(r.dataCode));
                if (r.acceptWrite) s2 += L", запись";
                return s2;
            }
            case GC_WRITTEN: {
                if (!r.bind.enabled) return master ? L"—" : L"— своё значение —";
                const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
                std::wstring s2 = fmt(L"%s %u", shortTable[r.bind.table & 3],
                                      unsigned(r.bind.address));
                if (r.bind.scale != 1.0 || r.bind.offset != 0.0)
                    s2 += fmt(L" ×%g%+g", r.bind.scale, r.bind.offset);
                return s2;
            }
            case GC_QUALITY: {
                if (master)
                    return r.fresh ? L"достоверно"
                                   : (r.haveWire ? L"нет ответа" : L"не прочитано");
                if (!have) return L"не кодируется";
                if (!r.bind.enabled) return L"достоверно";
                const bool declared =
                    SlaveDevice::isBitTable(r.bind.table)
                        ? d->bits(r.bind.table).defined(uint16_t(r.bind.address))
                        : d->regs(r.bind.table).defined(uint16_t(r.bind.address));
                return declared ? L"достоверно" : L"не актуально";
            }
            case GC_TIME: {
                uint64_t ts = master ? r.timeUs : 0;
                if (!master && r.bind.enabled)
                    if (const TagValue* t = d->tags.find(r.bind.table, r.bind.address)) ts = t->timeUs;
                return stampText(ts, TS_LOCAL);
            }
            default: return L"";
        }
    }

    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return L"";
        const Table t = g_gridSel.table;
        const bool bits = SlaveDevice::isBitTable(t);
        std::lock_guard dg(d->mtx);

        // Строка бита разложенного слова: адрес вида «20.3», значение 0/1,
        // остальное берётся у самого слова — это оно и есть.
        if (gr.bit >= 0) {
            const uint16_t word = d->regs(t).get(uint16_t(gr.addr));
            const bool on = ((word >> gr.bit) & 1) != 0;
            switch (col) {
                case GC_ADDR:  return L"    " + formatAddress(t, gr.addr, a.plcAddresses) +
                                      fmt(L".%d", gr.bit);
                case GC_VALUE: return on ? L"1" : L"0";
                case GC_HEX:   return on ? L"ON" : L"OFF";
                case GC_TYPE:  return fmt(L"бит %d%s", gr.bit,
                                          gr.bit == 15 ? L" (старший)" : gr.bit == 0 ? L" (младший)" : L"");
                case GC_TIME: {
                    const TagValue* tv = d->tags.find(t, gr.addr);
                    return tv ? stampText(tv->timeUs, tv->timeSource) : L"—";
                }
                default: return L"";
            }
        }

        if (col == GC_ADDR) return formatAddress(t, gr.addr, a.plcAddresses);
        if (col == GC_COMMENT) return toW(d->cellMeta(t, uint16_t(gr.addr)).comment);
        if (col == GC_TYPE) {
            if (bits) return L"Бит";
            const CellMeta m = d->cellMeta(t, uint16_t(gr.addr));
            std::wstring s = toW(formatName(m.format));
            // Порядок байт важен только там, где байтов больше двух.
            if (formatRegCount(m.format) > 1) s += L", " + toW(byteOrderName(m.order));
            else if (isExpanded(d->id, t, gr.addr)) s += L" — разложено на биты";
            return s;
        }
        // Значения эмулируемого устройства — наши собственные: сомневаться в
        // них не в чем, поэтому качество всегда хорошее. Время — когда значение
        // в последний раз менялось (мастером или правкой в таблице).
        if (col == GC_QUALITY) return toW(qualityName(TagQuality::ok()));
        if (col == GC_TIME) {
            const TagValue* tv = d->tags.find(t, gr.addr);
            return tv ? stampText(tv->timeUs, tv->timeSource) : L"—";
        }
        if (bits) {
            const bool v = d->bits(t).get(uint16_t(gr.addr));
            if (col == GC_VALUE) return v ? L"1" : L"0";
            if (col == GC_HEX)   return v ? L"ON" : L"OFF";
        } else {
            uint16_t r[4] = {0, 0, 0, 0};
            for (int k = 0; k < gr.regs && k < 4; ++k) r[k] = d->regs(t).get(uint16_t(gr.addr + uint32_t(k)));
            const CellMeta m = d->cellMeta(t, uint16_t(gr.addr));
            if (col == GC_VALUE) return formatValue(r, gr.regs, m.format, m.order);
            if (col == GC_HEX) {
                std::wstring s;
                for (int k = 0; k < gr.regs; ++k) {
                    if (k) s += L' ';
                    s += fmt(L"%04X", r[k]);
                }
                return s;
            }
        }
        if (col == GC_EXTRA) {
            for (const SimEntry& s : d->sims) {
                if (!s.enabled || s.table != t) continue;
                const uint32_t span = uint32_t(s.count) *
                                      uint32_t(SlaveDevice::isBitTable(t) ? 1 : formatRegCount(s.format));
                if (gr.addr >= s.address && gr.addr < uint32_t(s.address) + span) {
                    const bool running = a.engine && a.engine->simulationEnabled();
                    const bool wave = (s.kind == SIM_SINE || s.kind == SIM_SAWTOOTH ||
                                       s.kind == SIM_TRIANGLE || s.kind == SIM_SQUARE);
                    return fmt(L"%s, %s %u мс%s", toW(simKindName(s.kind)).c_str(),
                               wave ? L"период" : L"такт",
                               unsigned(wave ? s.cycleMs : s.periodMs),
                               running ? L"" : L" — остановлена");
                }
            }
            return L"";
        }
        if (col == GC_WRITTEN) {
            const WriteMark* mk = d->writeMarks.find(t, gr.addr);
            if (!mk) return L"";
            const uint64_t now = nowMillis();
            const uint64_t ago = (now > mk->atMs) ? (now - mk->atMs) : 0;
            if (ago < 1000)   return fmt(L"FC%02u, только что", unsigned(mk->fc));
            if (ago < 60000)  return fmt(L"FC%02u, %u с назад", unsigned(mk->fc), unsigned(ago / 1000));
            if (ago < 3600000) return fmt(L"FC%02u, %u мин назад", unsigned(mk->fc), unsigned(ago / 60000));
            return fmt(L"FC%02u, давно", unsigned(mk->fc));
        }
        return L"";
    }

    if (a.sel.kind == SEL_WRITE) {
        std::shared_ptr<WriteState> ws;
        WriteDef wd;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.writeIndexById(a.sel.writeId);
            if (idx < 0) return L"";
            wd = a.proj.writes[size_t(idx)];
            ws = a.proj.writeStates[size_t(idx)];
        }
        if (col == GC_COMMENT) return gr.bit >= 0 ? L"" : toW(wd.comment(uint16_t(gr.addr)));
        if (col == GC_ADDR) {
            // Строка бита разложенного слова: «    20.3».
            if (gr.bit >= 0)
                return L"    " + formatAddress(wd.table(), gr.addr, a.plcAddresses) +
                       fmt(L".%d", gr.bit);
            return formatAddress(wd.table(), gr.addr, a.plcAddresses);
        }
        if (col == GC_TYPE) {
            if (wd.isBitFc()) return L"Бит";
            if (gr.bit >= 0)
                return fmt(L"бит %d%s", gr.bit,
                           gr.bit == 15 ? L" (старший)" : gr.bit == 0 ? L" (младший)" : L"");
            std::wstring t = toW(formatName(gr.fmt));
            if (gr.regs > 1) t += L", " + toW(byteOrderName(gr.ord));
            else if (isExpanded(writeBitsOwner(wd.id), wd.table(), gr.addr))
                t += L" — разложено на биты";
            return t;
        }
        const uint32_t off = gr.addr - wd.address;
        if (gr.bit >= 0) {
            // Бит слова, которое уйдёт в прибор: берётся из значения записи.
            const bool on = off < wd.regs.size() && wordBit(wd.regs[off], gr.bit);
            if (col == GC_VALUE) return on ? L"1" : L"0";
            if (col == GC_HEX)   return on ? L"ON" : L"OFF";
            return L"";
        }
        if (wd.isBitFc()) {
            const bool v = (off < wd.bits.size()) && wd.bits[off] != 0;
            if (col == GC_VALUE) return v ? L"1" : L"0";
            if (col == GC_HEX)   return v ? L"ON" : L"OFF";
        } else {
            uint16_t r[4] = {0, 0, 0, 0};
            for (int k = 0; k < gr.regs && k < 4; ++k)
                if (off + uint32_t(k) < wd.regs.size()) r[k] = wd.regs[off + uint32_t(k)];
            if (col == GC_VALUE) return formatValue(r, gr.regs, gr.fmt, gr.ord);
            if (col == GC_HEX) {
                std::wstring s;
                for (int k = 0; k < gr.regs; ++k) { if (k) s += L' '; s += fmt(L"%04X", r[k]); }
                return s;
            }
        }
        if (col == GC_QUALITY || col == GC_TIME) {
            // Определение записи — исходящие данные: «качество» здесь значит,
            // дошла ли последняя отправка.
            std::lock_guard g(ws->mtx);
            if (col == GC_TIME)
                return ws->lastOkMs ? toW(clockString(ws->lastOkMs * 1000ull)) : L"—";
            if (!ws->lastError.empty())
                return toW(qualityName(TagQuality::bad(ws->lastExc ? QR_PROTOCOL_ERROR : QR_TIMEOUT)));
            if (!ws->ok) return toW(qualityName(TagQuality::bad(QR_NEVER_READ)));
            return toW(qualityName(TagQuality::ok()));
        }
        if (col == GC_EXTRA && off == 0) {
            std::lock_guard g(ws->mtx);
            if (!ws->lastError.empty()) return L"ошибка: " + toW(ws->lastError);
            if (ws->ok) {
                const uint64_t now = nowMillis();
                const uint64_t ago = (now > ws->lastOkMs) ? (now - ws->lastOkMs) : 0;
                if (ago < 1500) return L"отправлено";
                return fmt(L"отправлено %u с назад (успешно %llu)",
                           unsigned(ago / 1000), (unsigned long long)ws->ok);
            }
            return L"не отправлялось";
        }
        return L"";
    }

    if (a.sel.kind == SEL_POLL) {
        std::shared_ptr<PollState> ps;
        // Копируем из определения только нужное: копия всего PollDef вместе с
        // пояснениями на каждую ячейку каждой отрисовки — лишняя работа.
        uint16_t pAddr = 0;
        Table    pTable = TBL_HOLDING;
        bool     pBits = false;
        int      pId = 0;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            if (idx < 0) return L"";
            const PollDef& p = a.proj.polls[size_t(idx)];
            if (col == GC_COMMENT) return gr.bit >= 0 ? L"" : toW(p.comment(uint16_t(gr.addr)));
            pAddr = p.address;
            pTable = p.table();
            pBits = p.isBitFc();
            pId = p.id;
            ps = a.proj.pollStates[size_t(idx)];
        }
        if (col == GC_ADDR) {
            // Строка бита разложенного слова: «    20.3».
            if (gr.bit >= 0)
                return L"    " + formatAddress(pTable, gr.addr, a.plcAddresses) + fmt(L".%d", gr.bit);
            return formatAddress(pTable, gr.addr, a.plcAddresses);
        }
        if (col == GC_TYPE) {
            if (pBits) return L"Бит";
            if (gr.bit >= 0)
                return fmt(L"бит %d%s", gr.bit,
                           gr.bit == 15 ? L" (старший)" : gr.bit == 0 ? L" (младший)" : L"");
            std::wstring t = toW(formatName(gr.fmt));
            // Порядок байт важен только там, где байтов больше двух.
            if (gr.regs > 1) t += L", " + toW(byteOrderName(gr.ord));
            else if (isExpanded(-pId, pTable, gr.addr)) t += L" — разложено на биты";
            return t;
        }

        std::lock_guard g(ps->mtx);
        const uint32_t off = gr.addr - pAddr;
        // Качество и время у Modbus общие на весь ответ: отдельного признака
        // достоверности у регистра в протоколе нет.
        if (col == GC_QUALITY) return toW(qualityName(ps->quality));
        if (col == GC_TIME)    return stampText(ps->timeUs, ps->timeSource);
        // При неудачном обмене прежнее значение остаётся на экране, приглушённым:
        // в этом и смысл качества — видно и значение, и то, что верить ему уже
        // нельзя. Почему именно — говорят колонки «Статус» и «Качество».
        if (col == GC_EXTRA && !ps->valid)
            return gr.bit >= 0 ? L"" : ps->lastError.empty() ? L"нет данных" : toW(ps->lastError);
        if (gr.bit >= 0) {
            // Бит слова берётся из последнего прочитанного значения регистра.
            if (off >= ps->regs.size()) return (col == GC_VALUE || col == GC_HEX) ? L"—" : L"";
            const bool on = wordBit(ps->regs[off], gr.bit);
            if (col == GC_VALUE) return on ? L"1" : L"0";
            if (col == GC_HEX)   return on ? L"ON" : L"OFF";
            return L"";
        }
        if (pBits) {
            if (off >= ps->bits.size()) return L"—";
            const bool v = ps->bits[off] != 0;
            if (col == GC_VALUE) return v ? L"1" : L"0";
            if (col == GC_HEX)   return v ? L"ON" : L"OFF";
            if (col == GC_EXTRA) return L"";
        } else {
            if (off + uint32_t(gr.regs) > ps->regs.size()) return L"—";
            uint16_t r[4] = {0, 0, 0, 0};
            for (int k = 0; k < gr.regs && k < 4; ++k) r[k] = ps->regs[off + uint32_t(k)];
            if (col == GC_VALUE) return formatValue(r, gr.regs, gr.fmt, gr.ord);
            if (col == GC_HEX) {
                std::wstring s;
                for (int k = 0; k < gr.regs; ++k) { if (k) s += L' '; s += fmt(L"%04X", r[k]); }
                return s;
            }
            if (col == GC_EXTRA) return L"";
        }
    }
    return L"";
}

// ------------------------------------------- Правка значения в ячейке ------
// Значения slave-устройства и значения определения записи правятся одинаково:
// строка, Enter — готово. Модальный диалог для этого слишком тяжёл.

void gridEditCancel() {
    if (!g_gridEdit) return;
    HWND e = g_gridEdit;
    g_gridEdit = nullptr;          // сначала обнуляем: KILLFOCUS не должен зациклиться
    g_editRow = -1;
    g_editLogicalCol = GC_VALUE;
    DestroyWindow(e);
    if (g_grid) SetFocus(g_grid);
}

// Разбор адреса, введённого в ячейке. В режиме «Адреса ПЛК» на экране стоит
// 400001, и именно его пользователь и правит; но и обычный адрес принимается —
// ошибиться тут легче, чем понять отказ.
static bool parseAddressText(const std::wstring& text, Table t, uint32_t& out) {
    double v = 0;
    if (!parseValue(text, FMT_UNSIGNED, v) || v < 0) return false;
    const unsigned long long raw = (unsigned long long)(v);
    const unsigned base = (t == TBL_COIL) ? 0u : (t == TBL_DISCRETE) ? 100000u
                        : (t == TBL_INPUT) ? 300000u : 400000u;
    if (raw > base && raw <= base + 65536ull) { out = uint32_t(raw - base - 1); return true; }
    if (raw < 65536ull) { out = uint32_t(raw); return true; }
    return false;
}

// ------------------------------------------- Правка в окне опроса (мастер) --
// Значение, набранное в ячейке опроса, уходит в прибор разовой записью: FC05
// для катушки, FC06 для одного регистра, FC16 для длинного значения. Ответ
// приходит с потока канала, и о нём сообщает panelsTick — ждать его, держа
// интерфейс, незачем.
struct PendingCellWrite {
    std::shared_ptr<WriteRequest> req;
    std::wstring what;       // «40012 = 17.5»
    uint64_t     sentMs = 0;
};
static std::vector<PendingCellWrite> g_cellWrites;

static void cellWritesTick() {
    if (g_cellWrites.empty()) return;
    const uint64_t now = nowMillis();
    for (size_t i = 0; i < g_cellWrites.size();) {
        PendingCellWrite& pw = g_cellWrites[i];
        const int st = pw.req->state.load();
        if (st == 0 && now - pw.sentMs < 10000) { ++i; continue; }
        if (st == 1) {
            logAdd(fmt(L"Записано: %s", pw.what.c_str()));
        } else {
            std::string err;
            if (st == 2) { std::lock_guard g(pw.req->mtx); err = pw.req->error; }
            logAdd(fmt(L"Ошибка записи %s: %s", pw.what.c_str(),
                       st == 2 ? toW(err).c_str() : L"нет ответа за 10 с"));
            MessageBeep(MB_ICONWARNING);
        }
        g_cellWrites.erase(g_cellWrites.begin() + ptrdiff_t(i));
    }
}

// Можно ли писать в то, что опрашивается: катушки и регистры хранения — да,
// дискретные входы и входные регистры в Modbus только читаются.
static bool pollWritable(const PollDef& p) {
    return p.fc == FC_READ_COILS || p.fc == FC_READ_HOLDING;
}

// Последние прочитанные слова опроса, начиная с адреса addr. false — ответа
// ещё не было или адрес вне прочитанного.
static bool pollReadWords(int pollId, uint32_t addr, int count, uint16_t* out) {
    App& a = App::get();
    std::shared_ptr<PollState> ps;
    uint16_t start = 0;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(pollId);
        if (idx < 0) return false;
        start = a.proj.polls[size_t(idx)].address;
        ps = a.proj.pollStates[size_t(idx)];
    }
    std::lock_guard pg(ps->mtx);
    if (addr < start) return false;
    const uint32_t off = addr - start;
    if (off + uint32_t(count) > ps->regs.size()) return false;
    for (int k = 0; k < count; ++k) out[k] = ps->regs[off + uint32_t(k)];
    return true;
}

// Отправить запись в прибор опроса и поставить её итог в очередь отчёта
// (cellWritesTick). false — канал не запущен.
static bool pollSendWrite(const PollDef& p, const std::shared_ptr<WriteRequest>& req,
                          const std::wstring& what) {
    App& a = App::get();
    req->linkId = p.linkId;
    req->unitId = p.unitId;
    if (!a.engine || !a.engine->queueWrite(req->linkId, req)) {
        messageError(a.hMain, L"Канал не запущен — запись выполнить нельзя.");
        return false;
    }
    PendingCellWrite pw;
    pw.req = req;
    pw.what = what;
    pw.sentMs = nowMillis();
    g_cellWrites.push_back(pw);
    // Опрос перечитывается сразу после записи: иначе до следующего периода в
    // таблице стояло бы прежнее значение, и бит казался бы непереключившимся.
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(p.id);
        if (idx >= 0 && size_t(idx) < a.proj.pollStates.size())
            a.proj.pollStates[size_t(idx)]->trigger.store(true);
    }
    a.engine->pokeLink(p.linkId);
    return true;
}

// Адрес в строке опроса: сдвигает начало всего опроса так, чтобы эта строка
// встала на набранный адрес. Опрос — сплошной диапазон, отдельной строке
// адрес не назначить.
static bool pollEditAddress(const GridRow& gr, const std::wstring& text) {
    App& a = App::get();
    if (text.empty()) return true;
    std::wstring why, note;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return true;
        PollDef& p = a.proj.polls[size_t(idx)];
        uint32_t want = 0;
        if (!parseAddressText(text, p.table(), want)) return false;
        const uint32_t off = gr.addr - p.address;
        const uint32_t start = (want >= off) ? want - off : 0;
        if (want < off)                      why = L"начало опроса ушло бы ниже нуля";
        else if (start + p.quantity > 65536u) why = L"конец опроса вышел бы за 65535";
        else if (start != p.address) {
            const uint16_t was = p.address;
            p.address = uint16_t(start);
            p.pruneCells();          // вид значений, оставшихся вне диапазона
            a.proj.dirty = true;
            note = fmt(L"Опрос «%s»: начало перенесено с %s на %s", toW(p.name).c_str(),
                       formatAddress(p.table(), was, a.plcAddresses).c_str(),
                       formatAddress(p.table(), start, a.plcAddresses).c_str());
        }
    }
    if (!why.empty()) {
        messageError(a.hMain, L"Адрес не изменён: " + why + L".");
        return true;   // строку правки закрываем: повторять ввод незачем
    }
    if (note.empty()) return true;
    logAdd(note);
    // Строки пересобираются под новый диапазон; в дереве адрес стоит в подписи
    // узла.
    gridRefresh(true);
    treeRebuild();
    return true;
}

static bool pollEditComment(const GridRow& gr, const std::wstring& text) {
    App& a = App::get();
    std::lock_guard g(a.proj.cfgMtx);
    const int idx = a.proj.pollIndexById(a.sel.pollId);
    if (idx < 0) return true;
    a.proj.polls[size_t(idx)].setComment(uint16_t(gr.addr), toU8(text));
    a.proj.dirty = true;
    return true;
}

// Адрес в строке определения записи: как и в окне опроса, сдвигается начало
// всей записи. Значения, их вид и пояснения хранятся по номеру от начала и
// переезжают вместе с ним.
static bool writeEditAddress(const GridRow& gr, const std::wstring& text) {
    App& a = App::get();
    if (text.empty()) return true;
    std::wstring why, note;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return true;
        WriteDef& w = a.proj.writes[size_t(idx)];
        uint32_t want = 0;
        if (!parseAddressText(text, w.table(), want)) return false;
        const uint32_t off = gr.addr - w.address;
        const uint32_t start = (want >= off) ? want - off : 0;
        if (want < off)                                  why = L"начало записи ушло бы ниже нуля";
        else if (start + w.effectiveQuantity() > 65536u) why = L"конец записи вышел бы за 65535";
        else if (start != w.address) {
            const uint16_t was = w.address;
            // Разложенные слова помнятся по адресу — переносим и их.
            std::vector<uint32_t> open;
            for (uint32_t i = 0; i < w.effectiveQuantity(); ++i)
                if (g_bitRows.erase(expandKey(writeBitsOwner(w.id), w.table(), was + i)))
                    open.push_back(i);
            w.address = uint16_t(start);
            for (uint32_t i : open)
                g_bitRows.insert(expandKey(writeBitsOwner(w.id), w.table(), start + i));
            a.proj.dirty = true;
            note = fmt(L"Запись «%s»: начало перенесено с %s на %s", toW(w.name).c_str(),
                       formatAddress(w.table(), was, a.plcAddresses).c_str(),
                       formatAddress(w.table(), start, a.plcAddresses).c_str());
        }
    }
    if (!why.empty()) {
        messageError(a.hMain, L"Адрес не изменён: " + why + L".");
        return true;
    }
    if (note.empty()) return true;
    logAdd(note);
    gridRefresh(true);
    treeRebuild();
    return true;
}

static bool writeEditComment(const GridRow& gr, const std::wstring& text) {
    App& a = App::get();
    std::lock_guard g(a.proj.cfgMtx);
    const int idx = a.proj.writeIndexById(a.sel.writeId);
    if (idx < 0) return true;
    a.proj.writes[size_t(idx)].setComment(uint16_t(gr.addr), toU8(text));
    a.proj.dirty = true;
    return true;
}

static bool pollEditValue(const GridRow& gr, const std::wstring& text) {
    App& a = App::get();
    if (text.empty()) return true;
    PollDef p;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return true;
        p = a.proj.polls[size_t(idx)];
    }
    if (!pollWritable(p)) return true;

    auto req = std::make_shared<WriteRequest>();
    req->linkId  = p.linkId;
    req->unitId  = p.unitId;
    req->address = uint16_t(gr.addr);
    std::wstring shown;
    if (p.isBitFc()) {
        bool on = false;
        if (text == L"1" || text == L"ON" || text == L"on" || text == L"On") on = true;
        else if (text == L"0" || text == L"OFF" || text == L"off" || text == L"Off") on = false;
        else return false;
        req->fc = FC_WRITE_SINGLE_COIL;
        req->quantity = 1;
        req->bits.push_back(on ? 1 : 0);
        shown = on ? L"1" : L"0";
    } else if (gr.bit >= 0) {
        // Бит разложенного слова. Отдельной функции «записать бит регистра» в
        // Modbus нет, поэтому берём последнее прочитанное слово, меняем в нём
        // один бит и пишем слово целиком (FC06). Без прочитанного слова писать
        // нечего: остальные пятнадцать битов пришлось бы выдумать.
        bool on = false;
        if (text == L"1" || text == L"ON" || text == L"on" || text == L"On") on = true;
        else if (text == L"0" || text == L"OFF" || text == L"off" || text == L"Off") on = false;
        else return false;
        uint16_t word = 0;
        if (!pollReadWords(p.id, gr.addr, 1, &word)) {
            messageInfo(a.hMain, L"Слово ещё не прочитано из прибора — менять в нём бит не из чего. "
                                 L"Дождитесь ответа на опрос.");
            return true;
        }
        const uint16_t now = wordSetBit(word, gr.bit, on);
        req->fc = FC_WRITE_SINGLE_REG;
        req->quantity = 1;
        req->regs.push_back(now);
        shown = fmt(L"%04X (бит %d = %d)", unsigned(now), gr.bit, on ? 1 : 0);
    } else {
        double v = 0;
        if (!parseValue(text, gr.fmt, v)) return false;
        uint16_t out[4] = {0, 0, 0, 0};
        valueToRegs(v, gr.fmt, gr.ord, out);
        const int n = (gr.regs > 0 && gr.regs <= 4) ? gr.regs : 1;
        for (int k = 0; k < n; ++k) req->regs.push_back(out[k]);
        req->quantity = uint16_t(n);
        req->fc = (n == 1) ? FC_WRITE_SINGLE_REG : FC_WRITE_MULTI_REGS;
        shown = formatValue(out, n, gr.fmt, gr.ord);
    }
    pollSendWrite(p, req, fmt(L"%s = %s (прибор %u)",
                              formatAddress(p.table(), gr.addr, a.plcAddresses).c_str(),
                              shown.c_str(), unsigned(p.unitId)));
    return true;
}

// Записать введённое. Возвращает false, если строку разобрать не удалось.
static bool gridEditCommit() {
    if (!g_gridEdit || g_editRow < 0 || size_t(g_editRow) >= g_rows.size()) return true;
    App& a = App::get();
    const GridRow gr = g_rows[size_t(g_editRow)];

    wchar_t buf[256] = {0};
    GetWindowTextW(g_gridEdit, buf, 255);
    std::wstring text = buf;
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) text.erase(text.begin());
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.pop_back();

    // Адрес правится на месте так же, как значение: регистр переезжает вместе
    // со значением, типом и комментарием. Принимается и обычный адрес, и
    // классическая запись ПЛК (40001), если она сейчас включена.
    if (g_editLogicalCol == GC_ADDR) {
        if (a.sel.kind == SEL_POLL)  return pollEditAddress(gr, text);
        if (a.sel.kind == SEL_WRITE) return writeEditAddress(gr, text);
        if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return true;
        if (text.empty()) return true;
        const Table t = g_gridSel.table;
        uint32_t want = 0;
        if (!parseAddressText(text, t, want)) return false;
        if (want == gr.addr) return true;
        std::string why;
        bool ok = false;
        {
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return true;
            std::lock_guard dg(d->mtx);
            ok = d->moveValue(t, uint16_t(gr.addr), uint16_t(want), why);
        }
        if (!ok) {
            messageError(a.hMain, L"Адрес не изменён: " + toW(why));
            return true;   // строку правки закрываем: повторять ввод незачем
        }
        a.proj.dirty = true;
        logAdd(fmt(L"Регистр %s перенесён на адрес %s",
                   formatAddress(t, gr.addr, a.plcAddresses).c_str(),
                   formatAddress(t, want, a.plcAddresses).c_str()));
        gridRefresh(true);
        treeRebuild();
        return true;
    }

    // Комментарий — свойство регистра, а не значение: пустая строка здесь
    // значит «убрать пояснение», а не «ничего не вводили».
    if (g_editLogicalCol == GC_COMMENT) {
        if (a.sel.kind == SEL_POLL)  return pollEditComment(gr, text);
        if (a.sel.kind == SEL_WRITE) return writeEditComment(gr, text);
        if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return true;
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return true;
        const Table t = g_gridSel.table;
        std::lock_guard dg(d->mtx);
        CellMeta m = d->cellMeta(t, uint16_t(gr.addr));
        m.comment = toU8(text);
        d->cells.set(t, uint16_t(gr.addr), m);
        a.proj.dirty = true;
        return true;
    }
    if (text.empty()) return true;
    if (a.sel.kind == SEL_POLL) return pollEditValue(gr, text);

    auto parseBit = [](const std::wstring& s, bool& on) {
        if (s == L"1" || s == L"ON" || s == L"on" || s == L"On") { on = true; return true; }
        if (s == L"0" || s == L"OFF" || s == L"off" || s == L"Off") { on = false; return true; }
        return false;
    };

    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return true;
        const Table t = g_gridSel.table;
        std::lock_guard dg(d->mtx);
        // Бит разложенного слова: меняется только он, остальное слово остаётся
        // как было — читаем, правим один бит, пишем обратно.
        if (gr.bit >= 0) {
            bool on = false;
            if (!parseBit(text, on)) return false;
            const uint16_t was = d->regs(t).get(uint16_t(gr.addr));
            const uint16_t now = uint16_t(on ? (was | (1u << gr.bit)) : (was & ~(1u << gr.bit)));
            if (now != was) {
                d->regs(t).set(uint16_t(gr.addr), now);
                d->noteLocalWrite(t, gr.addr, 1);
                a.proj.dirty = true;
            }
            return true;
        }
        if (SlaveDevice::isBitTable(t)) {
            bool on = false;
            if (!parseBit(text, on)) return false;
            d->bits(t).set(uint16_t(gr.addr), on);
            d->noteLocalWrite(t, gr.addr, 1);
        } else {
            const CellMeta m = d->cellMeta(t, uint16_t(gr.addr));
            double v = 0;
            if (!parseValue(text, m.format, v)) return false;
            uint16_t out[4] = {0, 0, 0, 0};
            valueToRegs(v, m.format, m.order, out);
            for (int k = 0; k < gr.regs && k < 4; ++k)
                d->regs(t).set(uint16_t(gr.addr + uint32_t(k)), out[k]);
            d->noteLocalWrite(t, gr.addr, uint32_t(gr.regs));
        }
        a.proj.dirty = true;
        return true;
    }

    if (a.sel.kind == SEL_WRITE) {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return true;
        WriteDef& wd = a.proj.writes[size_t(idx)];
        const uint32_t off = gr.addr - wd.address;
        if (wd.isBitFc()) {
            bool on = false;
            if (!parseBit(text, on)) return false;
            if (off < wd.bits.size()) wd.bits[off] = on ? 1 : 0;
        } else if (gr.bit >= 0) {
            // Бит разложенного слова: меняется только он, остальные пятнадцать
            // остаются как были.
            bool on = false;
            if (!parseBit(text, on)) return false;
            if (off < wd.regs.size()) wd.regs[off] = wordSetBit(wd.regs[off], gr.bit, on);
        } else {
            double v = 0;
            if (!parseValue(text, gr.fmt, v)) return false;
            uint16_t out[4] = {0, 0, 0, 0};
            valueToRegs(v, gr.fmt, gr.ord, out);
            for (int k = 0; k < gr.regs && k < 4; ++k)
                if (off + uint32_t(k) < wd.regs.size()) wd.regs[off + uint32_t(k)] = out[k];
        }
        a.proj.dirty = true;
        return true;
    }
    return true;
}

// Высота текста поля правки — для вертикального центрирования в WM_NCCALCSIZE.
static int g_editTextH = 16;

// Рамка поля правки (§4.6): 1 px accent, снизу 2 px, радиус 2; зазор между
// рамкой и текстом — цвет поля. Углы снаружи скругления — цвет строки под
// полем (она выделена, фокус — в поле).
static void gridEditPaintFrame(HWND h) {
    HDC dc = GetWindowDC(h);
    if (!dc) return;
    RECT wr;
    GetWindowRect(h, &wr);
    POINT org = {0, 0};
    ClientToScreen(h, &org);
    RECT cr;
    GetClientRect(h, &cr);
    OffsetRect(&cr, org.x - wr.left, org.y - wr.top);
    OffsetRect(&wr, -wr.left, -wr.top);
    ExcludeClipRect(dc, cr.left, cr.top, cr.right, cr.bottom);
    const Palette& p = palette();
    fillRect(dc, wr, p.sel);
    aaRoundRect(dc, wr, float(dpiScale(2)), p.surface, p.accent, 1.0f);
    RECT b = {wr.left + 1, wr.bottom - 2, wr.right - 1, wr.bottom - 1};
    fillRect(dc, b, p.accent);
    ReleaseDC(h, dc);
}

static LRESULT CALLBACK gridEditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_NCCALCSIZE: {
        // 1 px слева/справа/сверху, 2 px снизу и центрирование текста по высоте:
        // однострочный EDIT пишет текст от верха клиентской области.
        RECT* r = w ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0]
                    : reinterpret_cast<RECT*>(l);
        const int hgt = r->bottom - r->top;
        r->left += 1;
        r->right -= 1;
        r->bottom -= 2;
        r->top += 1 + std::max(0, (hgt - 3 - g_editTextH) / 2);
        if (r->bottom < r->top) r->bottom = r->top;
        return 0;
    }
    case WM_NCPAINT:
        gridEditPaintFrame(h);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS;
    case WM_KEYDOWN:
        if (w == VK_RETURN) {
            if (!gridEditCommit()) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(h, EM_SETSEL, 0, -1);
                return 0;
            }
            const int next = g_editRow + 1;
            gridEditCancel();
            gridRefresh(false);
            // Enter переводит на следующую строку — так заполнять блок быстрее.
            if (next >= 0 && size_t(next) < g_rows.size()) {
                ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED);
                ListView_SetItemState(g_grid, next, LVIS_SELECTED | LVIS_FOCUSED,
                                      LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EnsureVisible(g_grid, next, FALSE);
            }
            return 0;
        }
        if (w == VK_ESCAPE) { gridEditCancel(); return 0; }
        break;
    case WM_KILLFOCUS:
        // Щелчок мимо — принимаем введённое, молча игнорируя мусор.
        if (g_gridEdit == h) {
            gridEditCommit();
            gridEditCancel();
            gridRefresh(false);
        }
        return 0;
    default:
        break;
    }
    return CallWindowProcW(g_editPrevProc, h, m, w, l);
}

// Открыть правку в строке row: значения или комментария.
static void gridEditBegin(int row, int logicalCol = GC_VALUE) {
    App& a = App::get();
    if (row < 0 || size_t(row) >= g_rows.size()) return;
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_WRITE &&
        a.sel.kind != SEL_POLL) return;
    // В окне опроса значение правится только там, куда Modbus умеет писать.
    if (logicalCol == GC_VALUE && a.sel.kind == SEL_POLL) {
        bool writable = false;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            writable = idx >= 0 && pollWritable(a.proj.polls[size_t(idx)]);
        }
        if (!writable) {
            messageInfo(a.hMain, L"Сюда записать нельзя: дискретные входы и входные регистры "
                                 L"в Modbus только читаются.");
            return;
        }
    }
    // У строки бита своих адреса и пояснения нет: они принадлежат слову.
    if ((logicalCol == GC_COMMENT || logicalCol == GC_ADDR) && g_rows[size_t(row)].bit >= 0) return;
    gridEditCancel();
    // Правится одна строка: выделение остальных снимаем, иначе после Enter
    // выделенными оставались бы все пройденные строки.
    if (ListView_GetSelectedCount(g_grid) > 1 ||
        !(ListView_GetItemState(g_grid, row, LVIS_SELECTED) & LVIS_SELECTED)) {
        ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED);
        ListView_SetItemState(g_grid, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }

    // Колонка может стоять не второй — её номер на экране зависит от того,
    // какие колонки сейчас показаны.
    const int col = gridColIndex(logicalCol);
    if (col < 0) return;

    // Прямоугольник ячейки считаем сами: у колонки 0 LVIR_BOUNDS отдаёт всю строку.
    RECT rr{};
    if (!ListView_GetItemRect(g_grid, row, &rr, LVIR_BOUNDS)) return;
    int x = rr.left;
    for (int c = 0; c < col; ++c) x += ListView_GetColumnWidth(g_grid, c);
    const RECT rc = {x, rr.top, x + ListView_GetColumnWidth(g_grid, col), rr.bottom};
    // Текст в поле выровнен как в колонке: значение — по правому краю.
    LVCOLUMNW lc{};
    lc.mask = LVCF_FMT;
    ListView_GetColumn(g_grid, col, &lc);
    const bool right = (lc.fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_RIGHT;

    {
        HDC sdc = GetDC(g_grid);
        HGDIOBJ of = SelectObject(sdc, uiFont());
        TEXTMETRICW tm{};
        if (GetTextMetricsW(sdc, &tm)) g_editTextH = tm.tmHeight;
        SelectObject(sdc, of);
        ReleaseDC(g_grid, sdc);
    }
    const std::wstring cur = gridCellText(row, col);
    g_gridEdit = CreateWindowExW(0, L"EDIT", cur.c_str(),
                                 WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | (right ? ES_RIGHT : ES_LEFT),
                                 rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                                 g_grid, HMENU(INT_PTR(GRID_EDIT_ID)), a.hInst, nullptr);
    if (!g_gridEdit) return;
    g_editRow = row;
    g_editLogicalCol = logicalCol;
    applyFont(g_gridEdit);
    g_editPrevProc = WNDPROC(SetWindowLongPtrW(g_gridEdit, GWLP_WNDPROC, LONG_PTR(gridEditProc)));
    // Поля 6 + рамка 1 = 7, как у текста ячейки; рамку пересчитать уже
    // нашим WM_NCCALCSIZE.
    SendMessageW(g_gridEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(dpiScale(6), dpiScale(6)));
    SetWindowPos(g_gridEdit, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    SendMessageW(g_gridEdit, EM_SETSEL, 0, -1);
    SetFocus(g_gridEdit);
}

std::vector<uint32_t> gridSelectedAddresses() {
    std::vector<uint32_t> out;
    if (!g_grid) return out;
    int row = -1;
    while ((row = ListView_GetNextItem(g_grid, row, LVNI_SELECTED)) >= 0) {
        if (size_t(row) >= g_rows.size()) continue;
        const uint32_t addr = g_rows[size_t(row)].addr;
        // Выбранные биты одного слова — это одно значение, а не шестнадцать.
        if (std::find(out.begin(), out.end(), addr) == out.end()) out.push_back(addr);
    }
    if (out.empty()) {
        const int f = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
        if (f >= 0 && size_t(f) < g_rows.size()) out.push_back(g_rows[size_t(f)].addr);
    }
    return out;
}

Table gridTable() { return g_gridSel.table; }

// Del — одна клавиша на всю программу, и что она удалит, зависит от того, где
// сейчас работает пользователь: в дереве — узел, в окне данных — регистры.
bool gridHasFocus() {
    const HWND f = GetFocus();
    return f && g_grid && f == g_grid;
}

int gridFocusedIndex() {
    if (!g_grid) return -1;
    int row = ListView_GetNextItem(g_grid, -1, LVNI_SELECTED);
    if (row < 0) row = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
    if (row < 0 || size_t(row) >= g_rows.size()) return -1;
    return int(g_rows[size_t(row)].addr);
}

// Можно ли разложить на биты то, что сейчас выбрано: только слово (значение в
// один регистр) в листе регистров. У float, long и прочих длинных значений
// «бит слова» — понятие без смысла, у битовых листов бит и так один.
// Окно данных показывает регистры, у которых есть слова: лист 3x/4x
// устройства или опрос функцией 03/04.
static bool gridShowsWords() {
    App& a = App::get();
    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE)
        return !SlaveDevice::isBitTable(g_gridSel.table);
    if (a.sel.kind == SEL_POLL) {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        return idx >= 0 && pollHasWords(a.proj.polls[size_t(idx)]);
    }
    if (a.sel.kind == SEL_WRITE) {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        return idx >= 0 && a.proj.writes[size_t(idx)].hasWords();
    }
    return false;
}

// Чьи это биты: номер устройства для листа, минус номер опроса для окна
// опроса, свой отрицательный диапазон для определения записи.
static int gridBitsOwner() {
    App& a = App::get();
    if (a.sel.kind == SEL_WRITE) return writeBitsOwner(a.sel.writeId);
    return a.sel.kind == SEL_POLL ? -a.sel.pollId : a.sel.deviceId;
}

// Текущая строка: с фокусом, а если его нет — первая выделенная.
static int gridCurrentRow() {
    if (!g_grid) return -1;
    int row = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
    if (row < 0) row = ListView_GetNextItem(g_grid, -1, LVNI_SELECTED);
    return (row >= 0 && size_t(row) < g_rows.size()) ? row : -1;
}

bool gridCanToggleBits() {
    if (!g_grid || !gridShowsWords()) return false;
    const int row = gridCurrentRow();
    if (row < 0) return false;
    return g_rows[size_t(row)].bit >= 0 || g_rows[size_t(row)].regs == 1;
}

bool gridBitsExpanded() {
    if (!gridCanToggleBits()) return false;
    const int row = gridCurrentRow();
    if (row < 0) return false;
    return isExpanded(gridBitsOwner(), g_gridSel.table, g_rows[size_t(row)].addr);
}

void gridToggleBits() {
    App& a = App::get();
    if (!gridCanToggleBits()) {
        messageInfo(a.hMain, L"Разложить на биты можно только слово — значение в один регистр.");
        return;
    }
    int row = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
    if (row < 0) row = ListView_GetNextItem(g_grid, -1, LVNI_SELECTED);
    if (row < 0 || size_t(row) >= g_rows.size()) return;
    const Table t = g_gridSel.table;
    const uint32_t addr = g_rows[size_t(row)].addr;
    const uint64_t key = expandKey(gridBitsOwner(), t, addr);
    const bool was = g_bitRows.count(key) != 0;
    if (was) g_bitRows.erase(key);
    else     g_bitRows.insert(key);
    gridRefresh(true);
    // Возвращаем выбор на само слово: после сворачивания строк стало меньше, а
    // после разложения под ним появились биты — и там, и там смотреть надо на
    // строку слова.
    ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED);
    for (size_t i = 0; i < g_rows.size(); ++i) {
        if (g_rows[i].addr != addr || g_rows[i].bit >= 0) continue;
        ListView_SetItemState(g_grid, int(i), LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_grid, int(i), FALSE);
        break;
    }
    logAdd(fmt(L"%s %s", was ? L"Свёрнуты биты слова" : L"Слово разложено на биты",
               formatAddress(t, addr, a.plcAddresses).c_str()));
}

void gridEditAddress() {
    if (!g_grid) return;
    App& a = App::get();
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_POLL &&
        a.sel.kind != SEL_WRITE) return;
    int row = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
    if (row < 0) row = ListView_GetNextItem(g_grid, -1, LVNI_SELECTED);
    gridEditBegin(row >= 0 ? row : 0, GC_ADDR);
}

void gridEditComment() {
    if (!g_grid) return;
    App& a = App::get();
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_POLL &&
        a.sel.kind != SEL_WRITE) return;
    int row = ListView_GetNextItem(g_grid, -1, LVNI_FOCUSED);
    if (row < 0) row = ListView_GetNextItem(g_grid, -1, LVNI_SELECTED);
    gridEditBegin(row >= 0 ? row : 0, GC_COMMENT);
}

void gridEditSelected() {
    if (!g_grid) return;
    App& a = App::get();
    // У точек МЭК и записей M-Bus значение правится не в ячейке: у мастера это
    // команда прибору, у эмулятора — правка списка.
    if (a.sel.kind == SEL_IECPOINTS || a.sel.kind == SEL_MBUSRECORDS ||
        a.sel.kind == SEL_BACOBJECTS || a.sel.kind == SEL_EIPPOINTS) {
        if (cmdCanSendCommand()) cmdSendCommand();
        else if (a.sel.kind == SEL_IECPOINTS) cmdEditIecPoints();
        else if (a.sel.kind == SEL_BACOBJECTS) cmdEditBacObjects();
        else if (a.sel.kind == SEL_EIPPOINTS) cmdEditEipPoints();
        else cmdEditMbusRecords();
        return;
    }
    const int row = gridCurrentRow();
    gridEditBegin(row >= 0 ? row : 0);
}

// Двойной щелчок: бит переключается сразу, значение — открывает правку.
static void gridActivateRow(int row) {
    App& a = App::get();
    if (row < 0 || size_t(row) >= g_rows.size()) return;
    const GridRow& gr = g_rows[size_t(row)];

    if (a.sel.kind == SEL_IECPOINTS || a.sel.kind == SEL_MBUSRECORDS ||
        a.sel.kind == SEL_BACOBJECTS || a.sel.kind == SEL_EIPPOINTS) {
        gridEditSelected();
        return;
    }

    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        const Table t = g_gridSel.table;
        if (gr.bit >= 0) {
            // Бит переключается щелчком — набирать 0 или 1 дольше.
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return;
            std::lock_guard dg(d->mtx);
            const uint16_t was = d->regs(t).get(uint16_t(gr.addr));
            d->regs(t).set(uint16_t(gr.addr), uint16_t(was ^ (1u << gr.bit)));
            d->noteLocalWrite(t, gr.addr, 1);
            a.proj.dirty = true;
            gridRefresh(false);
            return;
        }
        if (SlaveDevice::isBitTable(t)) {
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return;
            std::lock_guard dg(d->mtx);
            d->bits(t).set(uint16_t(gr.addr), !d->bits(t).get(uint16_t(gr.addr)));
            // Время изменения ставится так же, как при правке по F2.
            d->noteLocalWrite(t, gr.addr, 1);
            a.proj.dirty = true;
            gridRefresh(false);
            return;
        }
        gridEditBegin(row);
        return;
    }

    if (a.sel.kind == SEL_WRITE) {
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.writeIndexById(a.sel.writeId);
            if (idx >= 0 && a.proj.writes[size_t(idx)].isBitFc()) {
                WriteDef& wd = a.proj.writes[size_t(idx)];
                const uint32_t off = gr.addr - wd.address;
                if (off < wd.bits.size()) wd.bits[off] = wd.bits[off] ? 0 : 1;
                a.proj.dirty = true;
                gridRefresh(false);
                return;
            }
            // Бит разложенного слова переключается так же, как катушка.
            if (idx >= 0 && gr.bit >= 0) {
                WriteDef& wd = a.proj.writes[size_t(idx)];
                const uint32_t off = gr.addr - wd.address;
                if (off < wd.regs.size())
                    wd.regs[off] = wordSetBit(wd.regs[off], gr.bit, !wordBit(wd.regs[off], gr.bit));
                a.proj.dirty = true;
                gridRefresh(false);
                return;
            }
        }
        gridEditBegin(row);
        return;
    }

    if (a.sel.kind == SEL_POLL) {
        // Опрос показывает то, что отдал чужой прибор: правим не таблицу, а сам
        // прибор. Катушка переключается щелчком — уходит FC05 с обратным
        // значением; регистр набирается в ячейке и уходит FC06/FC16 по Enter.
        bool coil = false, cur = false, known = false;
        if (gr.bit >= 0) {
            // Бит разложенного слова: переключается щелчком, если регистр
            // вообще можно писать и его значение уже прочитано.
            bool writable = false;
            int pollId = 0;
            {
                std::lock_guard g(a.proj.cfgMtx);
                const int idx = a.proj.pollIndexById(a.sel.pollId);
                if (idx < 0) return;
                writable = pollWritable(a.proj.polls[size_t(idx)]);
                pollId = a.proj.polls[size_t(idx)].id;
            }
            if (!writable) {
                messageInfo(a.hMain, L"Сюда записать нельзя: входные регистры в Modbus только "
                                     L"читаются. Биты показаны для просмотра.");
                return;
            }
            uint16_t word = 0;
            if (!pollReadWords(pollId, gr.addr, 1, &word)) {
                messageInfo(a.hMain, L"Слово ещё не прочитано из прибора — менять в нём бит не "
                                     L"из чего. Дождитесь ответа на опрос.");
                return;
            }
            pollEditValue(gr, wordBit(word, gr.bit) ? L"0" : L"1");
            return;
        }
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            if (idx < 0) return;
            const PollDef& p = a.proj.polls[size_t(idx)];
            coil = (p.fc == FC_READ_COILS);
            if (coil) {
                std::shared_ptr<PollState> ps = a.proj.pollStates[size_t(idx)];
                std::lock_guard pg(ps->mtx);
                const uint32_t off = gr.addr - p.address;
                if (ps->valid && off < ps->bits.size()) { known = true; cur = ps->bits[off] != 0; }
            }
        }
        if (coil && known) {
            // Через общий путь записи: тот же запрос, тот же отчёт в журнале.
            pollEditValue(gr, cur ? L"0" : L"1");
            return;
        }
        gridEditBegin(row);
    }
}

// Показать в шапке окна данных тип выбранной строки. Списки «Тип» и «Порядок
// байт» работают в обе стороны: выбрали строку — видно, чем она является;
// выбрали тип — он применился к выделенным строкам. Так устроено и на листе
// устройства, и в окне опроса; у определения записи вид один на всё
// определение.
static void gridSyncTypeCombo() {
    App& a = App::get();
    if (!g_cbFormat || !g_cbOrder) return;
    Format f = a.gridFormat;
    ByteOrder o = a.gridOrder;
    const int row = gridCurrentRow();

    if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
        const Table t = g_gridSel.table;
        if (SlaveDevice::isBitTable(t)) return;   // у битов типа нет
        if (row < 0) return;
        const uint32_t addr = g_rows[size_t(row)].addr;
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        const CellMeta m = d->cellMeta(t, uint16_t(addr));
        f = m.format;
        o = m.order;
    } else if (a.sel.kind == SEL_POLL) {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        const PollDef& p = a.proj.polls[size_t(idx)];
        if (!pollHasWords(p)) return;
        const bool selected = row >= 0 && ListView_GetSelectedCount(g_grid) > 0;
        if (selected) { f = g_rows[size_t(row)].fmt; o = g_rows[size_t(row)].ord; }
        else          { f = p.format; o = p.order; }   // вид самого опроса
    } else if (a.sel.kind == SEL_WRITE) {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return;
        const WriteDef& w = a.proj.writes[size_t(idx)];
        if (!w.hasWords()) return;
        const bool selected = row >= 0 && ListView_GetSelectedCount(g_grid) > 0;
        if (selected) { f = g_rows[size_t(row)].fmt; o = g_rows[size_t(row)].ord; }
        else          { f = w.format; o = w.order; }   // вид самой записи
    } else {
        return;
    }
    if (f >= FMT_COUNT) f = FMT_UNSIGNED;
    if (o >= BO_COUNT)  o = BO_BIG;
    a.gridFormat = f;
    a.gridOrder  = o;
    // CB_SETCURSEL не шлёт CBN_SELCHANGE, поэтому обратно в таблицу это не
    // вернётся и чужие строки не тронет.
    if (SendMessageW(g_cbFormat, CB_GETCURSEL, 0, 0) != LRESULT(f))
        SendMessageW(g_cbFormat, CB_SETCURSEL, WPARAM(f), 0);
    if (SendMessageW(g_cbOrder, CB_GETCURSEL, 0, 0) != LRESULT(o))
        SendMessageW(g_cbOrder, CB_SETCURSEL, WPARAM(o), 0);
}

// Выделить строки значений с этими адресами (после пересборки строк номера
// меняются, а адреса — нет).
static void gridSelectAddresses(const std::vector<uint32_t>& addrs) {
    if (!g_grid) return;
    ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    bool first = true;
    for (size_t i = 0; i < g_rows.size(); ++i) {
        if (g_rows[i].bit >= 0) continue;
        if (std::find(addrs.begin(), addrs.end(), g_rows[i].addr) == addrs.end()) continue;
        ListView_SetItemState(g_grid, int(i), first ? (LVIS_SELECTED | LVIS_FOCUSED) : LVIS_SELECTED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        if (first) ListView_EnsureVisible(g_grid, int(i), FALSE);
        first = false;
    }
}

// Тип и порядок байт из шапки окна данных или из меню «Вид». У листа
// устройства и у окна опроса они относятся к выделенным значениям, а не ко
// всему листу: разнотипные регистры за тем и заведены, чтобы соседние строки
// не менялись заодно. changeFormat говорит, что именно выбрал пользователь:
// тип или порядок байт. Второе свойство у каждой строки остаётся своим —
// иначе смена порядка байт у пяти выделенных строк заодно переписала бы им
// тип по образцу той, на которой стоит фокус.
static void gridApplyFormatToSelection(bool changeFormat) {
    App& a = App::get();
    if (!g_grid) return;

    if (a.sel.kind == SEL_WRITE) {
        // Определение записи — по тем же правилам, что окно опроса: выделены
        // строки — вид получают они, ничего не выделено — меняется вид самой
        // записи (его берут значения, которым свой не задан). Сами слова при
        // этом не трогаются: меняется только то, как они читаются.
        const bool any = ListView_GetSelectedCount(g_grid) > 0;
        std::vector<uint32_t> addrs = any ? gridSelectedAddresses() : std::vector<uint32_t>();
        std::sort(addrs.begin(), addrs.end());
        size_t done = 0, refused = 0;
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.writeIndexById(a.sel.writeId);
            if (idx < 0) return;
            WriteDef& w = a.proj.writes[size_t(idx)];
            if (!w.hasWords()) return;
            name = toW(w.name);
            if (addrs.empty()) {
                if (changeFormat) w.format = a.gridFormat;
                else              w.order  = a.gridOrder;
            } else {
                for (uint32_t addr : addrs) {
                    const std::vector<PollDef::Row> rows = w.layout();
                    const PollDef::Row* cur = nullptr;
                    for (const PollDef::Row& r : rows)
                        if (r.addr == addr) { cur = &r; break; }
                    if (!cur) continue;
                    const Format f    = changeFormat ? a.gridFormat : cur->format;
                    const ByteOrder o = changeFormat ? cur->order : a.gridOrder;
                    if (w.setCell(uint16_t(addr), f, o)) ++done;
                    else ++refused;
                }
            }
            a.proj.dirty = true;
        }
        if (addrs.empty()) {
            logAdd(fmt(L"Запись «%s»: вид значений — %s, %s", name.c_str(),
                       toW(formatName(a.gridFormat)).c_str(), toW(byteOrderName(a.gridOrder)).c_str()));
        } else {
            if (done)
                logAdd(changeFormat
                           ? fmt(L"Запись «%s»: тип «%s» задан значениям: %u", name.c_str(),
                                 toW(formatName(a.gridFormat)).c_str(), unsigned(done))
                           : fmt(L"Запись «%s»: порядок байт «%s» задан значениям: %u", name.c_str(),
                                 toW(byteOrderName(a.gridOrder)).c_str(), unsigned(done)));
            if (refused)
                messageInfo(a.hMain, fmt(L"Не всем значениям удалось задать тип: %u не помещаются в "
                                         L"запись. Увеличьте количество регистров в определении "
                                         L"записи.", unsigned(refused)));
        }
        gridRefresh(true);
        if (!addrs.empty()) gridSelectAddresses(addrs);
        return;
    }

    if (a.sel.kind == SEL_POLL) {
        const bool any = ListView_GetSelectedCount(g_grid) > 0;
        std::vector<uint32_t> addrs = any ? gridSelectedAddresses() : std::vector<uint32_t>();
        std::sort(addrs.begin(), addrs.end());
        size_t done = 0, refused = 0;
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            if (idx < 0) return;
            PollDef& p = a.proj.polls[size_t(idx)];
            if (!pollHasWords(p)) return;
            name = toW(p.name);
            if (addrs.empty()) {
                // Ничего не выделено — меняется вид самого опроса: его получают
                // все значения, которым свой не задан.
                if (changeFormat) p.format = a.gridFormat;
                else              p.order  = a.gridOrder;
            } else {
                for (uint32_t addr : addrs) {
                    // Раскладка меняется по ходу: длинное значение могло уже
                    // забрать этот адрес — тогда строки с ним больше нет.
                    const std::vector<PollDef::Row> rows = p.layout();
                    const PollDef::Row* cur = nullptr;
                    for (const PollDef::Row& r : rows)
                        if (r.addr == addr) { cur = &r; break; }
                    if (!cur) continue;
                    const Format f    = changeFormat ? a.gridFormat : cur->format;
                    const ByteOrder o = changeFormat ? cur->order : a.gridOrder;
                    if (p.setCell(uint16_t(addr), f, o)) ++done;
                    else ++refused;
                }
            }
            a.proj.dirty = true;
        }
        if (addrs.empty()) {
            logAdd(fmt(L"Опрос «%s»: вид значений — %s, %s", name.c_str(),
                       toW(formatName(a.gridFormat)).c_str(), toW(byteOrderName(a.gridOrder)).c_str()));
        } else {
            if (done)
                logAdd(changeFormat
                           ? fmt(L"Опрос «%s»: тип «%s» задан значениям: %u", name.c_str(),
                                 toW(formatName(a.gridFormat)).c_str(), unsigned(done))
                           : fmt(L"Опрос «%s»: порядок байт «%s» задан значениям: %u", name.c_str(),
                                 toW(byteOrderName(a.gridOrder)).c_str(), unsigned(done)));
            if (refused)
                messageInfo(a.hMain, fmt(L"Не всем значениям удалось задать тип: %u не помещаются в "
                                         L"диапазон опроса. Увеличьте количество регистров в "
                                         L"определении опроса.", unsigned(refused)));
        }
        gridRefresh(true);
        if (!addrs.empty()) gridSelectAddresses(addrs);
        return;
    }

    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return;
    const Table t = g_gridSel.table;
    if (SlaveDevice::isBitTable(t)) return;
    if (ListView_GetSelectedCount(g_grid) == 0) return;

    std::vector<uint32_t> addrs = gridSelectedAddresses();
    if (addrs.empty()) return;
    std::sort(addrs.begin(), addrs.end());
    size_t n = 0;
    {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        // Сначала снимаем все выбранные значения, потом объявляем заново: иначе
        // растущее значение затирало бы соседнее ещё до того, как до него дойдёт
        // очередь.
        std::vector<CellMeta> metas;
        for (uint32_t addr : addrs) metas.push_back(d->cellMeta(t, uint16_t(addr)));
        std::vector<std::vector<uint16_t>> data;
        for (uint32_t addr : addrs) {
            std::vector<uint16_t> v;
            for (int k = 0; k < 4; ++k) v.push_back(d->regs(t).get(uint16_t(addr + uint32_t(k))));
            data.push_back(v);
        }
        for (uint32_t addr : addrs) d->removeValue(t, addr);
        uint32_t busyUntil = 0;       // конец предыдущего объявленного значения
        for (size_t i = 0; i < addrs.size(); ++i) {
            // Выделенный адрес, который уже накрыло предыдущее длинное
            // значение, отдельным значением не объявляем — он стал его частью.
            if (i > 0 && addrs[i] < busyUntil) continue;
            CellMeta m = metas[i];
            if (changeFormat) m.format = a.gridFormat;
            else              m.order  = a.gridOrder;
            const int span = formatRegCount(m.format);
            if (addrs[i] + uint32_t(span) > 65536) continue;
            d->defineValue(t, addrs[i], m);
            for (int k = 0; k < span && k < 4; ++k)
                d->regs(t).set(uint16_t(addrs[i] + uint32_t(k)), data[i][size_t(k)]);
            busyUntil = addrs[i] + uint32_t(span);
            ++n;
        }
        a.proj.dirty = true;
    }
    if (n) {
        treeRebuild();
        logAdd(changeFormat ? fmt(L"Тип «%s» задан выбранным регистрам: %u",
                                  toW(formatName(a.gridFormat)).c_str(), unsigned(n))
                            : fmt(L"Порядок байт «%s» задан выбранным регистрам: %u",
                                  toW(byteOrderName(a.gridOrder)).c_str(), unsigned(n)));
    }
    gridRefresh(true);
    gridSelectAddresses(addrs);
}

// Выбор типа или порядка байт — из списка над таблицей или из меню «Вид».
void gridSetFormat(Format f) {
    App& a = App::get();
    if (f >= FMT_COUNT) return;
    a.gridFormat = f;
    if (g_cbFormat) SendMessageW(g_cbFormat, CB_SETCURSEL, WPARAM(f), 0);
    gridEditCancel();
    gridApplyFormatToSelection(true);
    if (a.sel.kind != SEL_POLL && a.sel.kind != SEL_WRITE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_DEVICE)
        gridRefresh(true);
    updateMenuState();
}

void gridSetOrder(ByteOrder o) {
    App& a = App::get();
    if (o >= BO_COUNT) return;
    a.gridOrder = o;
    if (g_cbOrder) SendMessageW(g_cbOrder, CB_SETCURSEL, WPARAM(o), 0);
    gridEditCancel();
    gridApplyFormatToSelection(false);
    if (a.sel.kind != SEL_POLL && a.sel.kind != SEL_WRITE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_DEVICE)
        gridRefresh(true);
    updateMenuState();
}

bool gridShowsRegisters() { return gridShowsWords(); }

// ------------------------------- Свойства значения и биты слова в окне опроса
// Те же окна, что у листа устройства, но данные чужие: тип, порядок байт и
// комментарий хранятся в определении опроса, а биты пишутся в прибор.
void gridPollRegisterProps() {
    App& a = App::get();
    if (a.sel.kind != SEL_POLL) return;
    const int row = gridCurrentRow();
    if (row < 0) {
        messageInfo(a.hMain, L"Выберите значение в окне опроса.");
        return;
    }
    const GridRow gr = g_rows[size_t(row)];
    Format f = gr.fmt;
    ByteOrder o = gr.ord;
    std::string comment;
    Table t = TBL_HOLDING;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        const PollDef& p = a.proj.polls[size_t(idx)];
        if (!pollHasWords(p)) {
            messageInfo(a.hMain, L"Тип и порядок байт есть только у регистров (опрос функцией 03 "
                                 L"или 04).");
            return;
        }
        t = p.table();
        comment = p.comment(uint16_t(gr.addr));
    }
    if (!dlgPollRegister(a.hMain, t, gr.addr, f, o, comment)) return;
    bool fits = true;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        PollDef& p = a.proj.polls[size_t(idx)];
        if (f != gr.fmt || o != gr.ord) fits = p.setCell(uint16_t(gr.addr), f, o);
        p.setComment(uint16_t(gr.addr), comment);
        a.proj.dirty = true;
    }
    if (!fits)
        messageError(a.hMain, L"Тип не изменён: значение не помещается в диапазон опроса. "
                              L"Увеличьте количество регистров в определении опроса.");
    gridRefresh(true);
    gridSelectAddresses({gr.addr});
    logAdd(fmt(L"Изменены свойства значения %s", formatAddress(t, gr.addr, a.plcAddresses).c_str()));
}

void gridPollWordBits() {
    App& a = App::get();
    if (a.sel.kind != SEL_POLL) return;
    const int row = gridCurrentRow();
    if (row < 0) {
        messageInfo(a.hMain, L"Выберите регистр в окне опроса.");
        return;
    }
    const GridRow gr = g_rows[size_t(row)];
    PollDef p;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        p = a.proj.polls[size_t(idx)];
    }
    if (!pollHasWords(p)) {
        messageInfo(a.hMain, L"Биты слова есть только у регистров: катушки и дискретные входы — "
                             L"и так один бит на адрес.");
        return;
    }
    const int span = (gr.regs >= 1 && gr.regs <= 4) ? gr.regs : 1;
    uint16_t words[4] = {0, 0, 0, 0};
    if (!pollReadWords(p.id, gr.addr, span, words)) {
        messageInfo(a.hMain, L"Значение ещё не прочитано из прибора — раскладывать нечего. "
                             L"Запустите канал и дождитесь ответа на опрос.");
        return;
    }
    const std::wstring comment = toW(p.comment(uint16_t(gr.addr)));
    const uint32_t addr = gr.addr;
    std::function<bool(const uint16_t*, int)> apply;
    if (pollWritable(p)) {
        // Одно слово уходит FC06, длинное значение — FC16 целиком: половина
        // float в приборе хуже, чем лишний записанный регистр.
        apply = [p, addr](const uint16_t* w, int n) {
            App& app = App::get();
            auto req = std::make_shared<WriteRequest>();
            req->address  = uint16_t(addr);
            req->quantity = uint16_t(n);
            req->fc = (n == 1) ? FC_WRITE_SINGLE_REG : FC_WRITE_MULTI_REGS;
            std::wstring hex;
            for (int k = 0; k < n; ++k) {
                req->regs.push_back(w[k]);
                if (k) hex += L' ';
                hex += fmt(L"%04X", unsigned(w[k]));
            }
            return pollSendWrite(p, req, fmt(L"%s = %s (биты слова, прибор %u)",
                                             formatAddress(p.table(), addr, app.plcAddresses).c_str(),
                                             hex.c_str(), unsigned(p.unitId)));
        };
    }
    dlgWordBitsRemote(a.hMain, p.table(), addr, span, words, comment, apply);
}

// ---------------------- Свойства значения и биты слова в определении записи
// Те же два окна. Отличие от опроса одно: значения записи лежат в проекте, а
// не в приборе, поэтому «Применить» в окне битов меняет само определение — в
// прибор оно уйдёт обычной отправкой (F9 или по периоду).
void gridWriteRegisterProps() {
    App& a = App::get();
    if (a.sel.kind != SEL_WRITE) return;
    const int row = gridCurrentRow();
    if (row < 0) {
        messageInfo(a.hMain, L"Выберите значение в определении записи.");
        return;
    }
    const GridRow gr = g_rows[size_t(row)];
    Format f = gr.fmt;
    ByteOrder o = gr.ord;
    std::string comment;
    Table t = TBL_HOLDING;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return;
        const WriteDef& w = a.proj.writes[size_t(idx)];
        if (!w.hasWords()) {
            messageInfo(a.hMain, L"Тип и порядок байт есть только у регистров (запись функцией 06, "
                                 L"16 или 23).");
            return;
        }
        t = w.table();
        comment = w.comment(uint16_t(gr.addr));
    }
    if (!dlgPollRegister(a.hMain, t, gr.addr, f, o, comment, L"Значение записи")) return;
    bool fits = true;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return;
        WriteDef& w = a.proj.writes[size_t(idx)];
        if (f != gr.fmt || o != gr.ord) fits = w.setCell(uint16_t(gr.addr), f, o);
        w.setComment(uint16_t(gr.addr), comment);
        a.proj.dirty = true;
    }
    if (!fits)
        messageError(a.hMain, L"Тип не изменён: значение не помещается в запись. Увеличьте "
                              L"количество регистров в определении записи.");
    gridRefresh(true);
    gridSelectAddresses({gr.addr});
    logAdd(fmt(L"Изменены свойства значения %s", formatAddress(t, gr.addr, a.plcAddresses).c_str()));
}

void gridWriteWordBits() {
    App& a = App::get();
    if (a.sel.kind != SEL_WRITE) return;
    const int row = gridCurrentRow();
    if (row < 0) {
        messageInfo(a.hMain, L"Выберите регистр в определении записи.");
        return;
    }
    const GridRow gr = g_rows[size_t(row)];
    const int span = (gr.regs >= 1 && gr.regs <= 4) ? gr.regs : 1;
    const uint32_t addr = gr.addr;
    const int writeId = a.sel.writeId;
    uint16_t words[4] = {0, 0, 0, 0};
    std::wstring comment;
    Table t = TBL_HOLDING;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(writeId);
        if (idx < 0) return;
        const WriteDef& w = a.proj.writes[size_t(idx)];
        if (!w.hasWords()) {
            messageInfo(a.hMain, L"Биты слова есть только у регистров: катушки — и так один бит "
                                 L"на адрес.");
            return;
        }
        t = w.table();
        comment = toW(w.comment(uint16_t(addr)));
        const uint32_t off = addr - w.address;
        for (int k = 0; k < span; ++k)
            if (off + uint32_t(k) < w.regs.size()) words[k] = w.regs[off + uint32_t(k)];
    }
    const std::function<bool(const uint16_t*, int)> apply = [writeId, addr](const uint16_t* w,
                                                                         int n) {
        App& app = App::get();
        {
            std::lock_guard g(app.proj.cfgMtx);
            const int idx = app.proj.writeIndexById(writeId);
            if (idx < 0) return false;
            WriteDef& wd = app.proj.writes[size_t(idx)];
            if (addr < wd.address) return false;
            const uint32_t off = addr - wd.address;
            for (int k = 0; k < n; ++k)
                if (off + uint32_t(k) < wd.regs.size()) wd.regs[off + uint32_t(k)] = w[k];
            app.proj.dirty = true;
        }
        gridRefresh(false);
        return true;
    };
    dlgWordBitsRemote(a.hMain, t, addr, span, words, comment, apply, L"Применить");
}

// Заголовок таблицы двумя тонами (§4.6): часть до первого « — » — 14 px
// Semibold text, остаток — 14 px Regular textMuted.
static void gridPaintTitle(HDC target, const RECT& rcItem) {
    const int w = rcItem.right - rcItem.left, h = rcItem.bottom - rcItem.top;
    if (w <= 0 || h <= 0) return;
    wchar_t buf[512] = {0};
    GetWindowTextW(g_gridLabel, buf, 511);
    const std::wstring all = buf;
    const size_t cut = all.find(L" — ");
    const std::wstring head = all.substr(0, cut);
    const std::wstring tail = (cut == std::wstring::npos) ? std::wstring() : all.substr(cut);

    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ ob = SelectObject(dc, bmp);
    const Palette& p = palette();
    RECT r = {0, 0, w, h};
    fillRect(dc, r, p.surface);
    SetBkMode(dc, TRANSPARENT);
    const UINT fl = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT;
    HGDIOBJ of = SelectObject(dc, uiFontTitle());
    RECT m = r;
    DrawTextW(dc, head.c_str(), int(head.size()), &m, DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
    SetTextColor(dc, p.text);
    RECT hr = r;
    DrawTextW(dc, head.c_str(), int(head.size()), &hr, fl);
    if (!tail.empty() && m.right < r.right) {
        SelectObject(dc, uiFontTitleRegular());
        SetTextColor(dc, p.textMuted);
        RECT tr = {m.right, 0, w, h};
        DrawTextW(dc, tail.c_str(), int(tail.size()), &tr, fl);
    }
    SelectObject(dc, of);
    BitBlt(target, rcItem.left, rcItem.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Шапка панели данных (§3): 44 px + линия 1 px; комбобоксы 28 с y = 8,
// ширины 150 и 138, зазор 8, справа поле 12; заголовок с x = 12.
static int gridBarH() { return dpiScale(44); }

static LRESULT CALLBACK gridHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App& a = App::get();
    switch (m) {
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        const int barH = gridBarH();
        const int right = rc.right - dpiScale(12);
        const int orderX = right - dpiScale(138);
        const int fmtX = orderX - dpiScale(8) - dpiScale(150);
        const int cbY = dpiScale(8);
        int labelW = fmtX - dpiScale(12) - dpiScale(12);
        if (labelW < dpiScale(40)) labelW = dpiScale(40);
        // Четыре окна — одной транзакцией: при раздельных SetWindowPos между
        // ними успевает пройти перерисовка, и полоска над таблицей «дёргается».
        HDWP dwp = BeginDeferWindowPos(4);
        if (dwp) dwp = DeferWindowPos(dwp, g_gridLabel, nullptr, dpiScale(12), 0, labelW, barH,
                                      SWP_NOZORDER | SWP_NOACTIVATE);
        if (dwp) dwp = DeferWindowPos(dwp, g_cbFormat, nullptr, fmtX, cbY, dpiScale(150),
                                      dpiScale(220), SWP_NOZORDER | SWP_NOACTIVATE);
        if (dwp) dwp = DeferWindowPos(dwp, g_cbOrder, nullptr, orderX, cbY, dpiScale(138),
                                      dpiScale(220), SWP_NOZORDER | SWP_NOACTIVATE);
        if (dwp) dwp = DeferWindowPos(dwp, g_grid, nullptr, 0, barH + 1, rc.right,
                                      std::max(0, int(rc.bottom) - barH - 1),
                                      SWP_NOZORDER | SWP_NOACTIVATE);
        if (dwp) EndDeferWindowPos(dwp);
        gridEditCancel();
        return 0;
    }
    // Шапка — в цвет карточки, отделена от таблицы линией divider.
    case WM_ERASEBKGND: {
        RECT rc;
        if (GetClipBox(HDC(w), &rc) == NULLREGION) return 1;
        const Palette& p = palette();
        fillRect(HDC(w), rc, p.surface);
        RECT cl;
        GetClientRect(h, &cl);
        RECT line = {0, gridBarH(), cl.right, gridBarH() + 1};
        fillRect(HDC(w), line, p.divider);
        return 1;
    }
    case WM_DRAWITEM: {
        auto* di = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (di && di->hwndItem == g_gridLabel) {
            gridPaintTitle(di->hDC, di->rcItem);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (HIWORD(w) == CBN_SELCHANGE) {
            if (id == CB_FORMAT_ID)
                gridSetFormat(Format(SendMessageW(g_cbFormat, CB_GETCURSEL, 0, 0)));
            else if (id == CB_ORDER_ID)
                gridSetOrder(ByteOrder(SendMessageW(g_cbOrder, CB_GETCURSEL, 0, 0)));
        }
        return 0;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->hwndFrom != g_grid) break;
        if (nm->code == LVN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(l);
            if (di->item.mask & LVIF_TEXT) {
                static std::wstring tmp;
                tmp = gridCellText(di->item.iItem, di->item.iSubItem);
                di->item.pszText = const_cast<wchar_t*>(tmp.c_str());
            }
            return 0;
        }
        if (nm->code == NM_DBLCLK) {
            auto* ia = reinterpret_cast<NMITEMACTIVATE*>(l);
            if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_POLL ||
                a.sel.kind == SEL_WRITE) {
                const int logical = (ia->iSubItem >= 0 && size_t(ia->iSubItem) < g_gridCols.size())
                                        ? g_gridCols[size_t(ia->iSubItem)] : GC_VALUE;
                if (logical == GC_COMMENT) { gridEditBegin(ia->iItem, GC_COMMENT); return 0; }
                if (logical == GC_ADDR)    { gridEditBegin(ia->iItem, GC_ADDR); return 0; }
            }
            if (gridShowsWords() && ia->iItem >= 0 && size_t(ia->iItem) < g_rows.size() &&
                g_rows[size_t(ia->iItem)].bit < 0) {
                const int logical = (ia->iSubItem >= 0 && size_t(ia->iSubItem) < g_gridCols.size())
                                        ? g_gridCols[size_t(ia->iSubItem)] : GC_VALUE;
                if (logical == GC_HEX)  { cmdWordBits(); return 0; }
                if (logical == GC_TYPE) { cmdRegisterProps(); return 0; }
            }
            gridActivateRow(ia->iItem);
            return 0;
        }
        // Правая кнопка по строке: меню того, что с этой строкой можно сделать.
        if (nm->code == NM_RCLICK) {
            auto* ia = reinterpret_cast<NMITEMACTIVATE*>(l);
            if (ia->iItem >= 0) {
                ListView_SetItemState(g_grid, ia->iItem, LVIS_FOCUSED, LVIS_FOCUSED);
                // Щелчок по строке вне выделения выбирает её; по выделенной —
                // выделение сохраняем, иначе «удалить выбранные» удалило бы одну.
                if (!(ListView_GetItemState(g_grid, ia->iItem, LVIS_SELECTED) & LVIS_SELECTED)) {
                    ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED);
                    ListView_SetItemState(g_grid, ia->iItem, LVIS_SELECTED, LVIS_SELECTED);
                }
                SetFocus(g_grid);
            }
            POINT p;
            GetCursorPos(&p);
            HMENU menu = CreatePopupMenu();
            const bool sheet = (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE);
            const bool bits = sheet && SlaveDevice::isBitTable(g_gridSel.table);
            const bool haveRow = ia->iItem >= 0 && size_t(ia->iItem) < g_rows.size();
            if (sheet) {
                if (haveRow) {
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_VALUE,
                                bits ? L"Переключить бит\tF2" : L"Изменить значение\tF2");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDRESS, L"Изменить адрес…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_COMMENT, L"Изменить комментарий…");
                    if (!bits)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITS, L"Биты слова…\tF3");
                    if (!bits)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_REGPROPS, L"Свойства регистра…\tF4");
                    if (gridCanToggleBits())
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITROWS,
                                    gridBitsExpanded() ? L"Свернуть биты\tCtrl+B"
                                                       : L"Разложить на биты\tCtrl+B");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                }
                AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDBLOCK, L"Добавить блок регистров…");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_SHEETS, L"Листы устройства…");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_SIM, L"Симуляция значений…");
                if (haveRow) {
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_DELREGS, L"Удалить регистры\tDel");
                }
            } else if (a.sel.kind == SEL_WRITE) {
                if (haveRow) {
                    const bool words = gridShowsWords();
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_VALUE, L"Изменить значение\tF2");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDRESS, L"Изменить адрес…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_COMMENT, L"Изменить комментарий…");
                    // То же, что в окне опроса и на листе устройства.
                    if (words)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITS, L"Биты слова…\tF3");
                    if (words)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_REGPROPS, L"Свойства регистра…\tF4");
                    if (gridCanToggleBits())
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITROWS,
                                    gridBitsExpanded() ? L"Свернуть биты\tCtrl+B"
                                                       : L"Разложить на биты\tCtrl+B");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                }
                AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Отправить сейчас\tF9");
            } else if (a.sel.kind == SEL_POLL) {
                if (haveRow) {
                    const bool words = gridShowsWords();
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_VALUE, L"Записать значение\tF2");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_ADDRESS, L"Изменить адрес…");
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_COMMENT, L"Изменить комментарий…");
                    // То же, что на листе устройства: биты слова, тип и
                    // порядок байт значения, разложение на биты в таблице.
                    if (words)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITS, L"Биты слова…\tF3");
                    if (words)
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_REGPROPS, L"Свойства регистра…\tF4");
                    if (gridCanToggleBits())
                        AppendMenuW(menu, MF_STRING, IDM_EDIT_BITROWS,
                                    gridBitsExpanded() ? L"Свернуть биты\tCtrl+B"
                                                       : L"Разложить на биты\tCtrl+B");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                }
                AppendMenuW(menu, MF_STRING, IDM_EDIT_WRITE, L"Разовая запись…\tCtrl+W");
                AppendMenuW(menu, MF_STRING, IDM_RUN_INTERROGATE, L"Общий опрос\tF8");
            } else if (a.sel.kind == SEL_IECPOINTS) {
                if (cmdCanSendCommand())
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Отправить команду…\tF9");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_IECPOINTS, L"Точки МЭК 60870-5…");
            } else if (a.sel.kind == SEL_MBUSRECORDS) {
                if (cmdCanSendCommand())
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Команда прибору…\tF9");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_MBUSRECS, L"Записи M-Bus…");
            } else if (a.sel.kind == SEL_BACOBJECTS) {
                if (cmdCanSendCommand())
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Записать в объект…\tF9");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_BACOBJECTS, L"Объекты BACnet…");
                AppendMenuW(menu, MF_STRING, IDM_RUN_BACSCAN, L"Поиск приборов BACnet…");
            } else if (a.sel.kind == SEL_EIPPOINTS) {
                if (cmdCanSendCommand())
                    AppendMenuW(menu, MF_STRING, IDM_EDIT_SENDWRITE, L"Команда прибору…\tF9");
                AppendMenuW(menu, MF_STRING, IDM_EDIT_EIPPOINTS, L"Точки EtherNet/IP…");
                AppendMenuW(menu, MF_STRING, IDM_RUN_EIPSCAN, L"Поиск приборов EtherNet/IP…");
            }
            if (GetMenuItemCount(menu) > 0) {
                const int cmd = int(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                   p.x, p.y, 0, h, nullptr));
                if (cmd) PostMessageW(a.hMain, WM_COMMAND, WPARAM(cmd), 0);
            }
            DestroyMenu(menu);
            return 1;
        }
        if (nm->code == LVN_ITEMCHANGED) {
            auto* nv = reinterpret_cast<NMLISTVIEW*>(l);
            // Выделение или фокус сменились — показать в шапке вид текущей
            // строки (а когда выделение снято — вид самого опроса).
            if ((nv->uNewState ^ nv->uOldState) & (LVIS_SELECTED | LVIS_FOCUSED)) {
                gridSyncTypeCombo();
                // Пункты меню, зависящие от выбранной строки (и горячие клавиши
                // к ним: отключённый пункт меню глушит и свой акселератор).
                updateMenuState();
            }
            break;
        }
        // Выделение диапазона (Shift+щелчок, Shift+стрелки): у виртуального
        // списка оно приходит одним извещением на весь диапазон.
        if (nm->code == LVN_ODSTATECHANGED) {
            gridSyncTypeCombo();
            updateMenuState();
            break;
        }
        if (nm->code == LVN_KEYDOWN) {
            auto* kd = reinterpret_cast<NMLVKEYDOWN*>(l);
            if (kd->wVKey == VK_F2 || kd->wVKey == VK_RETURN) { gridEditSelected(); return 0; }
            // F3, F4 и Del приходят сюда, только если их не забрали
            // акселераторы главного окна (пункт меню выключен).
            if (kd->wVKey == VK_F3) { cmdWordBits(); return 0; }
            if (kd->wVKey == VK_F4) { cmdRegisterProps(); return 0; }
            if (kd->wVKey == VK_DELETE) { cmdDeleteRegisters(); return 0; }
            // Ctrl+A — выделить все строки: тип или порядок байт задаётся
            // сразу всему листу или опросу.
            if (kd->wVKey == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                ListView_SetItemState(g_grid, -1, LVIS_SELECTED, LVIS_SELECTED);
                return 0;
            }
            break;
        }
        // Прокрутка увела бы поле ввода со строки — закрываем правку.
        if (nm->code == LVN_BEGINSCROLL) { gridEditCancel(); break; }
        // Два вида выделения в таблице: жёлтым — строки, которые мастер записал
        // только что; серым — значения опроса, за которыми уже нет обмена.
        if (nm->code == NM_CUSTOMDRAW) {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
            const DWORD stage = cd->nmcd.dwDrawStage;

            // Снимок состояния один раз на весь кадр отрисовки. Раньше на КАЖДУЮ
            // строку брались мьютексы проекта и устройства и перебиралось кольцо
            // из 128 отметок — при активном опросе это и делало окно «тяжёлым».
            // Теперь всё берётся один раз здесь, а строки рисуются без блокировок.
            static std::vector<WriteMark> s_fresh;
            static bool s_pollStale = false;
            static uint64_t s_nowMs = 0;
            static std::vector<UINT> s_align;     // выравнивание колонок — из шапки
            static bool s_hexMono = true;
            if (stage == CDDS_PREPAINT) {
                s_fresh.clear();
                s_pollStale = false;
                s_nowMs = nowMillis();
                s_align.assign(g_gridCols.size(), DT_LEFT);
                for (size_t c = 0; c < g_gridCols.size(); ++c) {
                    LVCOLUMNW lc{};
                    lc.mask = LVCF_FMT;
                    if (ListView_GetColumn(g_grid, int(c), &lc) &&
                        (lc.fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_RIGHT)
                        s_align[c] = DT_RIGHT;
                }
                // «Hex» и «На линии» — байты, моноширинным; «Приоритет» BACnet
                // и «Тип» EtherNet/IP в той же колонке — обычный текст.
                s_hexMono = a.sel.kind != SEL_BACOBJECTS && a.sel.kind != SEL_EIPPOINTS;
                if (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) {
                    std::lock_guard g(a.proj.cfgMtx);
                    if (SlaveDevice* d = a.proj.findDevice(a.sel.deviceId)) {
                        std::lock_guard dg(d->mtx);
                        s_fresh = d->writeMarks.freshMarks(g_gridSel.table, nowMillis(),
                                                           kWriteHighlightMs);
                    }
                } else if (a.sel.kind == SEL_POLL) {
                    std::lock_guard g(a.proj.cfgMtx);
                    const int idx = a.proj.pollIndexById(a.sel.pollId);
                    if (idx >= 0 && size_t(idx) < a.proj.pollStates.size()) {
                        PollState& ps = *a.proj.pollStates[size_t(idx)];
                        std::lock_guard pg(ps.mtx);
                        s_pollStale = !ps.quality.good() && ps.quality.reason != QR_NEVER_READ;
                    }
                }
                return CDRF_NOTIFYITEMDRAW;
            }

            if (stage == CDDS_ITEMPREPAINT) {
                const Palette& p = palette();
                const int row = int(cd->nmcd.dwItemSpec);
                RowPaint rp;
                rp.bg = (row & 1) ? p.surfaceAlt : p.surface;
                if ((a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE) &&
                    row >= 0 && size_t(row) < g_rows.size()) {
                    // Свежая запись мастера: фон flash, за kWriteHighlightMs
                    // линейно (8 шагов) уходит в фон строки. HC — рамка.
                    const uint32_t addr = g_rows[size_t(row)].addr;
                    const WriteMark* newest = nullptr;
                    for (const WriteMark& m : s_fresh)
                        if (m.covers(g_gridSel.table, addr) && (!newest || m.atMs > newest->atMs))
                            newest = &m;
                    if (newest) {
                        const uint64_t age = s_nowMs > newest->atMs ? s_nowMs - newest->atMs : 0;
                        const int step = int(std::min<uint64_t>(7, age * 8 / kWriteHighlightMs));
                        if (p.highContrast) rp.frame = p.accent;
                        else rp.bg = mixColor(p.flash, rp.bg, step / 8.0f);
                    }
                }
                // Значение осталось на экране, но обменом уже не подтверждено —
                // серый текст говорит это раньше, чем взгляд дойдёт до колонки
                // качества, и не зависит от того, показана она или скрыта.
                const bool stale = a.sel.kind == SEL_POLL && s_pollStale;
                const bool pollOrWrite = a.sel.kind == SEL_POLL || a.sel.kind == SEL_WRITE;
                paintListRow(g_grid, cd->nmcd.hdc, row, rp, g_lkGrid.hot,
                             g_gridEdit && GetFocus() == g_gridEdit,
                             [&](int c, CellPaint& cp) {
                    cp.text = gridCellText(row, c);
                    if (size_t(c) < s_align.size()) cp.align = s_align[size_t(c)];
                    switch (gridColAt(c)) {
                    case GC_HEX:
                        cp.fg = p.textMuted;
                        if (s_hexMono) cp.font = monoFont();
                        break;
                    case GC_TYPE: case GC_WRITTEN: case GC_TIME:
                        cp.fg = p.textMuted;
                        break;
                    case GC_EXTRA:
                        // «Статус» опроса и «Состояние» записи — точка + текст.
                        if (pollOrWrite) qualityLook(cp.text, cp.dot, cp.ring);
                        else            cp.fg = p.textMuted;
                        break;
                    case GC_QUALITY:
                        qualityLook(cp.text, cp.dot, cp.ring);
                        break;
                    default:
                        break;
                    }
                    if (!cp.text.empty() && cp.text[0] == L'—') { cp.fg = p.textTertiary; cp.dot = CLR_NONE; }
                    if (stale) cp.fg = p.textStale;
                });
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_DODEFAULT;
        }
        break;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createGridPanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = gridHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVGridPanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_gridHost = CreateWindowExW(0, L"MBVGridPanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                 0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);

    // Заголовок рисуем сами (WM_DRAWITEM хоста): два тона и два начертания.
    g_gridLabel = CreateWindowExW(0, L"STATIC", L"Ничего не выбрано",
                                  WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
                                  0, 0, 10, 10, g_gridHost, nullptr, a.hInst, nullptr);
    SendMessageW(g_gridLabel, WM_SETFONT, WPARAM(uiFontTitle()), TRUE);

    // Поле выбора комбобокса — 28 px (§3): высоту элемента подбираем так,
    // чтобы окно целиком вышло 28 при любой рамке темы.
    auto comboHeight = [](HWND cb) {
        RECT r{};
        GetWindowRect(cb, &r);
        const int h0 = r.bottom - r.top;
        const int ih = int(SendMessageW(cb, CB_GETITEMHEIGHT, WPARAM(-1), 0));
        const int want = ih + dpiScale(28) - h0;
        if (h0 > 0 && ih > 0 && want > 0) SendMessageW(cb, CB_SETITEMHEIGHT, WPARAM(-1), want);
    };

    g_cbFormat = CreateWindowExW(0, L"COMBOBOX", L"",
                                 WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST,
                                 0, 0, 10, 200, g_gridHost, HMENU(INT_PTR(CB_FORMAT_ID)),
                                 a.hInst, nullptr);
    applyFont(g_cbFormat);
    for (int i = 0; i < FMT_COUNT; ++i)
        SendMessageW(g_cbFormat, CB_ADDSTRING, 0, LPARAM(toW(formatName(Format(i))).c_str()));
    SendMessageW(g_cbFormat, CB_SETCURSEL, WPARAM(a.gridFormat), 0);
    comboHeight(g_cbFormat);

    g_cbOrder = CreateWindowExW(0, L"COMBOBOX", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST,
                                0, 0, 10, 200, g_gridHost, HMENU(INT_PTR(CB_ORDER_ID)),
                                a.hInst, nullptr);
    applyFont(g_cbOrder);
    for (int i = 0; i < BO_COUNT; ++i)
        SendMessageW(g_cbOrder, CB_ADDSTRING, 0, LPARAM(toW(byteOrderName(ByteOrder(i))).c_str()));
    SendMessageW(g_cbOrder, CB_SETCURSEL, WPARAM(a.gridOrder), 0);
    comboHeight(g_cbOrder);
    SetWindowTheme(g_cbFormat, palette().dark ? L"DarkMode_CFD" : L"CFD", nullptr);
    SetWindowTheme(g_cbOrder,  palette().dark ? L"DarkMode_CFD" : L"CFD", nullptr);
    noFadeInstall(g_cbFormat);
    noFadeInstall(g_cbOrder);

    // Без сетки: строки различаются чередованием фона (см. NM_CUSTOMDRAW),
    // выделение — на всю строку в стиле Проводника. Строк можно выделить
    // несколько (Ctrl, Shift, Ctrl+A): тип, порядок байт и удаление относятся
    // к выделенным значениям. С LVS_SINGLESEL «выделенные строки», о которых
    // говорят и списки над таблицей, и руководство, всегда были одной строкой.
    g_grid = CreateWindowExW(0, WC_LISTVIEWW, L"",
                             WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA |
                             LVS_SHOWSELALWAYS,
                             0, 0, 10, 10, g_gridHost, HMENU(INT_PTR(GRID_ID)), a.hInst, nullptr);
    ListView_SetExtendedListViewStyle(g_grid, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    themeExplorer(g_grid);
    applyFont(g_grid);
    // Строка 24, своя шапка колонок 28, наведение и правка — §4.6, §5.5–5.6.
    gridSetColumns();
    listDecorate(g_grid, &g_lkGrid, dpiScale(24), true);
    return g_gridHost;
}

// ===========================================================================
//                            Монитор обмена
// ===========================================================================
static HWND g_monHost = nullptr, g_mon = nullptr;
static std::vector<TrafficEntry> g_monData;
static uint64_t g_monLastSeq = 0;

enum { MON_ID = 620 };

// Перевести кадр ASCII в байты: ':' в начале, две шестнадцатеричные цифры на
// байт, CR/LF в конце. Возвращает число полученных байт (адрес + PDU + LRC).
static std::wstring monCellText(int row, int col) {
    if (row < 0 || size_t(row) >= g_monData.size()) return L"";
    const TrafficEntry& e = g_monData[size_t(row)];
    App& a = App::get();
    switch (col) {
    case 0: return fmt(L"%llu", (unsigned long long)e.seq);
    case 1: return toW(clockString(e.tsUs));
    case 2: {
        std::lock_guard g(a.proj.cfgMtx);
        for (const auto& l : a.proj.links)
            if (l.id == e.linkId) return toW(l.name);
        return fmt(L"#%d", e.linkId);
    }
    case 3:
        if (e.dir == DIR_TX) return L"Tx →";
        if (e.dir == DIR_RX) return L"← Rx";
        if (e.dir == DIR_ERR) return L"!";
        return L"·";
    case 4: {
        std::wstring s;
        wchar_t b[8];
        for (uint16_t i = 0; i < e.len; ++i) {
            swprintf(b, 8, L"%02X ", e.data[i]);
            s += b;
        }
        if (s.empty() && e.note[0]) s = toW(e.note);
        return s;
    }
    case 5: {
        std::wstring s;
        if (e.note[0]) s = toW(e.note);
        if (e.flags & TF_CRC_ERROR) s += s.empty() ? L"ОШИБКА CRC/LRC" : L" | ОШИБКА CRC/LRC";
        if (e.flags & TF_LEN_ERROR) s += s.empty() ? L"ОШИБКА ДЛИНЫ" : L" | ОШИБКА ДЛИНЫ";
        if (e.flags & TF_TIMEOUT)   s += s.empty() ? L"ТАЙМ-АУТ" : L" | ТАЙМ-АУТ";
        if (e.flags & TF_LINK_ERROR) s += s.empty() ? L"ОШИБКА ЛИНИИ" : L" | ОШИБКА ЛИНИИ";
        if (e.flags & TF_IGNORED)   s += s.empty() ? L"не наш адрес" : L" | не наш адрес";
        if (e.flags & TF_INJECTED)  s += s.empty() ? L"инжектор отказов" : L" | инжектор";
        if (e.flags & TF_BROADCAST) s += s.empty() ? L"широковещательный" : L" | широковещательный";
        if (a.showDecode) {
            const std::string d = TrafficLog::decodeEntry(e);
            if (!d.empty()) {
                if (!s.empty()) s += L" | ";
                s += toW(d);
            }
        }
        return s;
    }
    default:
        return L"";
    }
}

// Монитор держит хвост журнала в своём буфере и на каждом тике забирает из
// журнала только новое. Если журнал очистили (seq меньше последнего
// виденного) — начинает заново.
static const size_t kMonKeep = 5000;

void monitorClear() {
    App::get().proj.traffic.clear();
    g_monData.clear();
    monitorRefresh();
}

void monitorRefresh() {
    if (!g_mon) return;
    App& a = App::get();
    const uint64_t last = g_monData.empty() ? 0 : g_monData.back().seq;
    static std::vector<TrafficEntry> fresh;
    a.proj.traffic.snapshotSince(last, fresh, kMonKeep);
    if (a.proj.traffic.size() == 0) g_monData.clear();     // журнал очищен
    if (!fresh.empty()) {
        if (fresh.size() >= kMonKeep) {
            g_monData.swap(fresh);
        } else {
            g_monData.insert(g_monData.end(), fresh.begin(), fresh.end());
            if (g_monData.size() > kMonKeep)
                g_monData.erase(g_monData.begin(),
                                g_monData.begin() + ptrdiff_t(g_monData.size() - kMonKeep));
        }
    }
    ListView_SetItemCountEx(g_mon, int(g_monData.size()), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    listFitLastColumn(g_mon, &g_lkMon);
    if (a.autoScrollMon && !g_monData.empty())
        ListView_EnsureVisible(g_mon, int(g_monData.size()) - 1, FALSE);
    listUpdateHot(g_mon, &g_lkMon);              // строки уехали из-под мыши
    InvalidateRect(g_mon, nullptr, FALSE);
}

static LRESULT CALLBACK monHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        SetWindowPos(g_mon, nullptr, 0, 0, rc.right, rc.bottom, SWP_NOZORDER);
        return 0;
    }
    case WM_ERASEBKGND:
        eraseSurface(h, HDC(w));
        return 1;
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->hwndFrom != g_mon) break;
        if (nm->code == LVN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(l);
            if (di->item.mask & LVIF_TEXT) {
                static std::wstring tmp;
                tmp = monCellText(di->item.iItem, di->item.iSubItem);
                di->item.pszText = const_cast<wchar_t*>(tmp.c_str());
            }
            return 0;
        }
        if (nm->code == NM_CUSTOMDRAW) {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
            switch (cd->nmcd.dwDrawStage) {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW;
            case CDDS_ITEMPREPAINT: {
                // §4.7: без зебры — её роль играет фон TX; ошибки, тайм-ауты и
                // исключения — своим фоном и цветом «Разбора»; служебные строки
                // приглушены; «Кадр» — моноширинным.
                const int i = int(cd->nmcd.dwItemSpec);
                if (i < 0 || size_t(i) >= g_monData.size()) return CDRF_SKIPDEFAULT;
                const Palette& p = palette();
                const TrafficEntry& e = g_monData[size_t(i)];
                RowPaint rp;
                rp.bg = p.surface;
                COLORREF tone = CLR_NONE;
                bool errRow = false;
                if (e.flags & (TF_CRC_ERROR | TF_LEN_ERROR | TF_LINK_ERROR)) {
                    rp.bg = p.errBg; tone = p.err; errRow = true;
                } else if (e.flags & TF_TIMEOUT) {
                    rp.bg = p.warnBg; tone = p.warn;
                } else if (e.flags & TF_EXCEPTION) {
                    rp.bg = p.excBg; tone = p.exc;
                } else if (e.dir == DIR_TX) {
                    rp.bg = p.txRowBg;
                }
                const bool info = e.dir == DIR_INFO || e.dir == DIR_ERR;
                paintListRow(g_mon, cd->nmcd.hdc, i, rp, g_lkMon.hot, false,
                             [&](int c, CellPaint& cp) {
                    cp.text = monCellText(i, c);
                    switch (c) {
                    case 0: case 1: case 2: cp.fg = p.textMuted; break;
                    case 3:
                        cp.fg = e.dir == DIR_TX ? p.tx : e.dir == DIR_RX ? p.rx : p.textMuted;
                        if (errRow) cp.fg = p.err;
                        break;
                    case 4: cp.font = monoFont(); break;
                    default: break;
                    }
                    if (info) cp.fg = p.textMuted;
                    if (c == 5 && tone != CLR_NONE) cp.fg = tone;
                });
                return CDRF_SKIPDEFAULT;
            }
            default:
                return CDRF_DODEFAULT;
            }
        }
        break;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createMonitorPanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = monHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVMonPanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_monHost = CreateWindowExW(0, L"MBVMonPanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);
    g_mon = CreateWindowExW(0, WC_LISTVIEWW, L"",
                            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL,
                            0, 0, 10, 10, g_monHost, HMENU(INT_PTR(MON_ID)), a.hInst, nullptr);
    ListView_SetExtendedListViewStyle(g_mon, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    themeExplorer(g_mon);
    // Шрифт — UI (цифры у Segoe UI табличные); моноширинный — только «Кадр».
    SendMessageW(g_mon, WM_SETFONT, WPARAM(uiFont()), TRUE);

    struct { const wchar_t* t; int w; } cols[] = {
        {L"№", 60}, {L"Время", 80}, {L"Канал", 100}, {L"Напр.", 48},
        {L"Кадр", 330}, {L"Разбор", 420},
    };
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    for (int i = 0; i < 6; ++i) {
        c.iSubItem = i;
        c.pszText = const_cast<wchar_t*>(cols[i].t);
        c.cx = dpiScale(cols[i].w);
        ListView_InsertColumn(g_mon, i, &c);
    }
    g_lkMon.lastMinW = dpiScale(420);         // «Разбор» — до края, не уже исходной
    listDecorate(g_mon, &g_lkMon, dpiScale(20), true);
    return g_monHost;
}

// ===========================================================================
//                                 События
// ===========================================================================
// Монитор обмена показывает кадры — что пролетело по линии. Журнал событий
// показывает смысл: какая точка когда изменилась и можно ли ей верить. Для
// Modbus это записи мастера, поднятие и падение линии и — если попросить —
// изменения значений по конкретному определению опроса. Для 104 и DNP3 сюда
// же лягут спонтанные события от устройства, ради чего журнал и сделан.
static HWND g_evtHost = nullptr, g_evt = nullptr;
static std::vector<Event> g_evtData;
static uint64_t g_evtLastSeq = 0;
enum { EVT_ID = 640 };

static std::wstring evtCellText(int row, int col) {
    App& a = App::get();
    if (row < 0 || size_t(row) >= g_evtData.size()) return L"";
    const Event& e = g_evtData[size_t(row)];

    switch (col) {
    case 0: return fmt(L"%llu", (unsigned long long)e.seq);
    case 1: return e.value.timeUs ? toW(wallClockString(e.value.timeUs)) : L"";
    case 2: {
        std::lock_guard g(a.proj.cfgMtx);
        for (const auto& l : a.proj.links)
            if (l.id == e.linkId) return toW(l.name);
        return fmt(L"#%d", e.linkId);
    }
    case 3: {
        std::lock_guard g(a.proj.cfgMtx);
        if (e.deviceId) {
            for (const auto& d : a.proj.devices)
                if (d->id == e.deviceId) return toW(d->name);
        }
        if (e.defId) {
            for (const auto& p : a.proj.polls)
                if (p.id == e.defId) return toW(p.name);
        }
        return L"";
    }
    case 4:
        if (e.kind == EV_LINK) return L"";
        return formatAddress(e.table, e.addr, a.plcAddresses);
    case 5: return toW(e.value.value.text());
    case 6: return toW(qualityName(e.value.quality));
    case 7: return toW(e.note);
    default: return L"";
    }
}

void eventsRefresh() {
    if (!g_evt) return;
    App& a = App::get();
    const size_t n = a.proj.events.size();
    g_evtData.resize(n);
    for (size_t i = 0; i < n; ++i) a.proj.events.at(i, g_evtData[i]);
    ListView_SetItemCountEx(g_evt, int(g_evtData.size()), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    listFitLastColumn(g_evt, &g_lkEvt);
    if (a.autoScrollMon && !g_evtData.empty())
        ListView_EnsureVisible(g_evt, int(g_evtData.size()) - 1, FALSE);
    listUpdateHot(g_evt, &g_lkEvt);
    InvalidateRect(g_evt, nullptr, FALSE);
}

static LRESULT CALLBACK evtHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        SetWindowPos(g_evt, nullptr, 0, 0, rc.right, rc.bottom, SWP_NOZORDER);
        return 0;
    }
    case WM_ERASEBKGND:
        eraseSurface(h, HDC(w));
        return 1;
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->hwndFrom != g_evt) break;
        if (nm->code == LVN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(l);
            if (di->item.mask & LVIF_TEXT) {
                static std::wstring tmp;
                tmp = evtCellText(di->item.iItem, di->item.iSubItem);
                di->item.pszText = const_cast<wchar_t*>(tmp.c_str());
            }
            return 0;
        }
        if (nm->code == NM_CUSTOMDRAW) {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                // §4.8: как монитор, но с зеброй; плохое качество — фон warnBg,
                // события канала приглушены; «Качество» — точка + текст.
                const int i = int(cd->nmcd.dwItemSpec);
                if (i < 0 || size_t(i) >= g_evtData.size()) return CDRF_SKIPDEFAULT;
                const Palette& p = palette();
                const Event& e = g_evtData[size_t(i)];
                const TagQuality q = e.value.quality;
                RowPaint rp;
                rp.bg = (i & 1) ? p.surfaceAlt : p.surface;
                if (!q.good() && e.kind != EV_LINK) rp.bg = p.warnBg;
                const bool link = e.kind == EV_LINK;
                paintListRow(g_evt, cd->nmcd.hdc, i, rp, g_lkEvt.hot, false,
                             [&](int c, CellPaint& cp) {
                    cp.text = evtCellText(i, c);
                    if (c <= 2) cp.fg = p.textMuted;
                    if (c == 6 && !link) {
                        if (q.good()) cp.dot = p.ok;
                        else if (q.reason == QR_NEVER_READ) { cp.dot = p.stopped; cp.ring = true; }
                        else if (q.reason == QR_TIMEOUT || q.reason == QR_NOT_CONNECTED ||
                                 q.reason == QR_STALE || q.q == Q_UNCERTAIN) cp.dot = p.warn;
                        else cp.dot = p.err;
                    }
                    if (link) cp.fg = p.textMuted;
                });
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_DODEFAULT;
        }
        break;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createEventsPanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = evtHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVEvtPanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_evtHost = CreateWindowExW(0, L"MBVEvtPanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);
    g_evt = CreateWindowExW(0, WC_LISTVIEWW, L"",
                            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL,
                            0, 0, 10, 10, g_evtHost, HMENU(INT_PTR(EVT_ID)), a.hInst, nullptr);
    ListView_SetExtendedListViewStyle(g_evt, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    themeExplorer(g_evt);
    SendMessageW(g_evt, WM_SETFONT, WPARAM(uiFont()), TRUE);

    struct { const wchar_t* t; int w; } cols[] = {
        {L"№", 60}, {L"Время", 80}, {L"Канал", 110}, {L"Устройство / опрос", 150},
        {L"Адрес", 80}, {L"Значение", 90}, {L"Качество", 120}, {L"Пояснение", 260},
    };
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    for (int i = 0; i < 8; ++i) {
        c.iSubItem = i;
        c.pszText = const_cast<wchar_t*>(cols[i].t);
        c.cx = dpiScale(cols[i].w);
        ListView_InsertColumn(g_evt, i, &c);
    }
    g_lkEvt.lastMinW = dpiScale(260);         // «Пояснение» — до края
    listDecorate(g_evt, &g_lkEvt, dpiScale(20), true);
    return g_evtHost;
}

// ===========================================================================
//                                 Журнал
// ===========================================================================
static HWND g_logHost = nullptr, g_log = nullptr;

void logAdd(const std::wstring& s) {
    if (!g_log) return;
    const std::wstring line = toW(clockString(nowMicros())) + L"  " + s;
    const int n = int(SendMessageW(g_log, LB_ADDSTRING, 0, LPARAM(line.c_str())));
    while (SendMessageW(g_log, LB_GETCOUNT, 0, 0) > 2000)
        SendMessageW(g_log, LB_DELETESTRING, 0, 0);
    SendMessageW(g_log, LB_SETTOPINDEX, WPARAM(n), 0);
}

// Журнал (§4.8): строки рисуем сами (LBS_OWNERDRAWFIXED) — фон surface,
// текст text моноширинным, строка 20, поле слева 12.
static LRESULT CALLBACK logHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        SetWindowPos(g_log, nullptr, 0, 0, rc.right, rc.bottom, SWP_NOZORDER);
        return 0;
    }
    case WM_ERASEBKGND:
        eraseSurface(h, HDC(w));
        return 1;
    case WM_CTLCOLORLISTBOX: {
        HDC dc = HDC(w);
        SetTextColor(dc, palette().text);
        SetBkColor(dc, palette().surface);
        return LRESULT(surfaceBrush());
    }
    case WM_MEASUREITEM: {
        auto* mi = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
        if (mi && mi->CtlType == ODT_LISTBOX) {
            mi->itemHeight = UINT(dpiScale(20));
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        auto* di = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (!di || di->CtlType != ODT_LISTBOX) break;
        const Palette& p = palette();
        fillRect(di->hDC, di->rcItem, p.surface);
        if (di->itemID == UINT(-1)) return TRUE;
        const int len = int(SendMessageW(di->hwndItem, LB_GETTEXTLEN, di->itemID, 0));
        if (len > 0) {
            std::wstring s(size_t(len) + 1, L'\0');
            SendMessageW(di->hwndItem, LB_GETTEXT, di->itemID, LPARAM(&s[0]));
            s.resize(size_t(len));
            RECT tr = di->rcItem;
            tr.left += dpiScale(12);
            HGDIOBJ of = SelectObject(di->hDC, monoFont());
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, p.text);
            DrawTextW(di->hDC, s.c_str(), len, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_LEFT);
            SelectObject(di->hDC, of);
        }
        return TRUE;
    }
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createLogPanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = logHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVLogPanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_logHost = CreateWindowExW(0, L"MBVLogPanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);
    g_log = CreateWindowExW(0, L"LISTBOX", L"",
                            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
                            LBS_NOINTEGRALHEIGHT | LBS_NOSEL | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
                            0, 0, 10, 10, g_logHost, HMENU(INT_PTR(630)), a.hInst, nullptr);
    SendMessageW(g_log, WM_SETFONT, WPARAM(monoFont()), TRUE);
    SendMessageW(g_log, LB_SETITEMHEIGHT, 0, dpiScale(20));
    SendMessageW(g_log, LB_SETHORIZONTALEXTENT, 2000, 0);
    themeExplorer(g_log);
    return g_logHost;
}

// ===========================================================================
//                                Свойства
// ===========================================================================
static HWND g_propsHost = nullptr, g_props = nullptr;

// Панель свойств обновляется пять раз в секунду. Раньше она при этом целиком
// удалялась и собиралась заново — список мигал, терял выделение, а щелчок по
// нему попадал в пустоту между двумя перестройками: панель казалась
// «зависшей». Теперь строки сначала собираются в список, и в окно уходят только
// изменившиеся значения; перестройка — лишь когда сменился сам набор строк.
// Вид строки (§4.9): обычная, первая строка группы (Semibold в обеих
// колонках) или разделитель групп (линия divider вместо прежней строки «—»).
enum PropKind : uint8_t { PROP_NORMAL = 0, PROP_GROUP, PROP_DIVIDER };
// Тон значения: ненулевые счётчики ошибок — err, исключений — exc,
// тайм-аутов — warn; «Состояние» канала — с точкой статуса.
enum PropTone : uint8_t { PT_NONE = 0, PT_ERR, PT_WARN, PT_EXC,
                          PT_DOT_STOP, PT_DOT_RUN, PT_DOT_CONN, PT_DOT_WARN, PT_DOT_ERR };
struct PropRow {
    const wchar_t* name;
    std::wstring   value;
    uint8_t        kind = PROP_NORMAL;
    uint8_t        tone = PT_NONE;
};
static std::vector<PropRow> g_propRows;        // что собрали в этот раз
static std::vector<PropRow> g_propShown;       // что сейчас стоит в окне

static void propsAdd(const wchar_t* name, const std::wstring& value,
                     uint8_t kind = PROP_NORMAL, uint8_t tone = PT_NONE) {
    g_propRows.push_back({name, value, kind, tone});
}
// Счётчик: ненулевой — тоном tone.
static void propsCount(const wchar_t* name, unsigned long long v, uint8_t tone) {
    propsAdd(name, fmt(L"%llu", v), PROP_NORMAL, v ? tone : uint8_t(PT_NONE));
}

static void propsCommit() {
    // Новое — сразу в g_propShown: по нему рисуются строки (custom draw).
    g_propShown.swap(g_propRows);
    const std::vector<PropRow>& now = g_propShown;
    const std::vector<PropRow>& was = g_propRows;
    bool sameShape = was.size() == now.size();
    for (size_t i = 0; sameShape && i < now.size(); ++i)
        if (std::wcscmp(was[i].name, now[i].name) != 0 || was[i].kind != now[i].kind)
            sameShape = false;

    if (!sameShape) {
        SendMessageW(g_props, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(g_props);
        for (size_t i = 0; i < now.size(); ++i) {
            LVITEMW it{};
            it.mask = LVIF_TEXT;
            it.iItem = int(i);
            it.pszText = const_cast<wchar_t*>(now[i].name);
            const int r = ListView_InsertItem(g_props, &it);
            ListView_SetItemText(g_props, r, 1, const_cast<wchar_t*>(now[i].value.c_str()));
        }
        SendMessageW(g_props, WM_SETREDRAW, TRUE, 0);
        listFitLastColumn(g_props, &g_lkProps);
        listUpdateHot(g_props, &g_lkProps);
        InvalidateRect(g_props, nullptr, TRUE);
    } else {
        for (size_t i = 0; i < now.size(); ++i) {
            // ListView_SetItemText — макрос с фигурными скобками: только в блоке.
            if (was[i].value != now[i].value) {
                ListView_SetItemText(g_props, int(i), 1, const_cast<wchar_t*>(now[i].value.c_str()));
            } else if (was[i].tone != now[i].tone) {
                ListView_RedrawItems(g_props, int(i), int(i));
            }
        }
    }
    g_propRows.clear();
}

void propsRefresh() {
    if (!g_props) return;
    App& a = App::get();
    g_propRows.clear();

    std::lock_guard g(a.proj.cfgMtx);

    if (a.sel.kind == SEL_LINK || a.sel.kind == SEL_DEVICE ||
        a.sel.kind == SEL_TABLE || a.sel.kind == SEL_POLL) {
        LinkConfig* lc = a.proj.findLink(a.sel.linkId);
        if (lc) {
            LinkStats& st = a.proj.statsFor(lc->id);
            propsAdd(L"Канал", toW(lc->name), PROP_GROUP);
            propsAdd(L"Тип", toW(linkKindName(lc->kind)));
            propsAdd(L"Параметры", toW(lc->describe()));
            propsAdd(L"Роль", lc->role == ROLE_SLAVE ? L"slave (эмуляция)" : L"master (опрос)");
            static const uint8_t kDotTone[] = {PT_DOT_STOP, PT_DOT_RUN, PT_DOT_CONN, PT_DOT_WARN,
                                               PT_DOT_ERR};
            const int ds = linkDotCompute(lc->id, st, nowMillis());
            propsAdd(L"Состояние", toW(st.getStatus()), PROP_NORMAL, kDotTone[ds]);
            propsAdd(L"Передано кадров", fmt(L"%llu", (unsigned long long)st.tx.load()));
            propsAdd(L"Принято кадров", fmt(L"%llu", (unsigned long long)st.rx.load()));
            propsCount(L"Ошибки CRC/LRC", st.errCrc.load(), PT_ERR);
            propsCount(L"Тайм-ауты", st.errTimeout.load(), PT_WARN);
            propsCount(L"Прочие ошибки", st.errOther.load(), PT_ERR);
            propsCount(L"Исключения", st.exceptions.load(), PT_EXC);
            propsAdd(L"Чужие адреса", fmt(L"%llu", (unsigned long long)st.ignored.load()));
            if (lc->kind == LINK_TCP_SERVER)
                propsAdd(L"Соединений", fmt(L"%d", st.clients.load()));
            if (lc->role == ROLE_MASTER)
                propsAdd(L"Последний отклик", fmt(L"%.1f мс", st.lastRoundTripUs.load() / 1000.0));
        }
    }

    if (a.sel.kind == SEL_DEVICE || a.sel.kind == SEL_TABLE) {
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            std::lock_guard dg(d->mtx);
            propsAdd(L"", L"", PROP_DIVIDER);
            propsAdd(L"Устройство", toW(d->name), PROP_GROUP);
            propsAdd(L"Unit ID", fmt(L"%u", unsigned(d->unitId)));
            propsAdd(L"Coils (0x)", fmt(L"%u", d->coil.definedCount()));
            propsAdd(L"Discrete Inputs (1x)", fmt(L"%u", d->discrete.definedCount()));
            propsAdd(L"Input Registers (3x)", fmt(L"%u", d->input.definedCount()));
            propsAdd(L"Holding Registers (4x)", fmt(L"%u", d->holding.definedCount()));
            propsAdd(L"Принято запросов", fmt(L"%llu", (unsigned long long)d->rxFrames));
            propsAdd(L"Отправлено ответов", fmt(L"%llu", (unsigned long long)d->txFrames));
            propsCount(L"Ответов-исключений", d->excFrames, PT_EXC);
            propsCount(L"Ошибочных кадров", d->errFrames, PT_ERR);
            propsAdd(L"Счётчик событий (FC11)", fmt(L"%u", unsigned(d->eventCounter)));
            propsAdd(L"Симуляций", fmt(L"%u", unsigned(d->sims.size())));
            if (d->listenOnlyForced)
                propsAdd(L"Режим Listen Only", L"включён мастером (FC08/04) — устройство молчит",
                         PROP_NORMAL, PT_WARN);
            if (d->fault.enabled) {
                std::wstring f;
                if (d->fault.responseDelayMs) f += fmt(L"задержка %u мс; ", d->fault.responseDelayMs);
                if (d->fault.dropPercent) f += fmt(L"потери %u%%; ", unsigned(d->fault.dropPercent));
                if (d->fault.corruptPercent) f += fmt(L"порча CRC %u%%; ", unsigned(d->fault.corruptPercent));
                if (d->fault.forcedException) f += fmt(L"исключение %u; ", unsigned(d->fault.forcedException));
                if (d->fault.listenOnly) f += L"listen only; ";
                propsAdd(L"Инжектор отказов", f.empty() ? L"включён" : f);
            }
        }
    }

    if (a.sel.kind == SEL_POLL) {
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx >= 0) {
            const PollDef& p = a.proj.polls[size_t(idx)];
            PollState& ps = *a.proj.pollStates[size_t(idx)];
            std::lock_guard pg(ps.mtx);
            propsAdd(L"", L"", PROP_DIVIDER);
            propsAdd(L"Опрос", toW(p.name), PROP_GROUP);
            propsAdd(L"Функция", toW(fcName(p.fc)));
            propsAdd(L"Адрес / количество", fmt(L"%u / %u", unsigned(p.address), unsigned(p.quantity)));
            propsAdd(L"Период", fmt(L"%u мс", unsigned(p.periodMs)));
            propsAdd(L"Запросов", fmt(L"%llu", (unsigned long long)ps.tx));
            propsAdd(L"Ответов", fmt(L"%llu", (unsigned long long)ps.rx));
            propsCount(L"Тайм-аутов", ps.timeouts, PT_WARN);
            propsCount(L"Ошибок", ps.errs, PT_ERR);
            propsCount(L"Исключений", ps.excs, PT_EXC);
            if (ps.lastExc) propsAdd(L"Последнее исключение", toW(excName(ps.lastExc)), PROP_NORMAL, PT_EXC);
            if (!ps.lastError.empty()) propsAdd(L"Последняя ошибка", toW(ps.lastError), PROP_NORMAL, PT_ERR);
            if (ps.minUs != 0xFFFFFFFFu)
                propsAdd(L"Отклик мин/сред/макс",
                         fmt(L"%.1f / %.1f / %.1f мс", ps.minUs / 1000.0, ps.avgUs / 1000.0,
                             ps.maxUs / 1000.0));
        }
    }

    if (a.sel.kind == SEL_ROOT || a.sel.kind == SEL_NONE) {
        propsAdd(L"Проект", toW(a.proj.title), PROP_GROUP);
        propsAdd(L"Файл", a.proj.fileName.empty() ? L"(не сохранён)" : toW(a.proj.fileName));
        propsAdd(L"Каналов", fmt(L"%u", unsigned(a.proj.links.size())));
        propsAdd(L"Устройств", fmt(L"%u", unsigned(a.proj.devices.size())));
        propsAdd(L"Опросов", fmt(L"%u", unsigned(a.proj.polls.size())));
        propsAdd(L"Записей в мониторе", fmt(L"%u", unsigned(a.proj.traffic.size())));
    }

    propsCommit();
}

// Строка свойств (§4.9): без зебры; метка textMuted, значение text; первая
// строка группы — Semibold text в обеих колонках; разделитель групп — линия
// divider посередине от 12 до ширины − 12.
static LRESULT propsCustomDraw(NMLVCUSTOMDRAW* cd) {
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    const int i = int(cd->nmcd.dwItemSpec);
    if (i < 0 || size_t(i) >= g_propShown.size()) return CDRF_SKIPDEFAULT;
    const Palette& p = palette();
    const PropRow& pr = g_propShown[size_t(i)];
    HDC dc = cd->nmcd.hdc;
    if (pr.kind == PROP_DIVIDER) {
        RECT row{}, cl;
        if (!ListView_GetItemRect(g_props, i, &row, LVIR_BOUNDS)) return CDRF_SKIPDEFAULT;
        GetClientRect(g_props, &cl);
        row.right = std::max(row.right, cl.right);
        fillRect(dc, row, p.surface);
        const int y = (row.top + row.bottom) / 2;
        RECT line = {row.left + dpiScale(12), y, row.right - dpiScale(12), y + 1};
        fillRect(dc, line, p.divider);
        return CDRF_SKIPDEFAULT;
    }
    RowPaint rp;
    rp.bg = p.surface;
    paintListRow(g_props, dc, i, rp, g_lkProps.hot, false, [&](int c, CellPaint& cp) {
        cp.text = c == 0 ? std::wstring(pr.name) : c == 1 ? pr.value : std::wstring();
        if (c == 1) cp.padL = 0;                 // значение — сразу за колонкой меток 152
        if (pr.kind == PROP_GROUP) {
            cp.font = uiFontBold();
            cp.fg = p.text;
            return;
        }
        if (c == 0) { cp.fg = p.textMuted; return; }
        switch (pr.tone) {
        case PT_ERR:  cp.fg = p.err;  break;
        case PT_WARN: cp.fg = p.warn; break;
        case PT_EXC:  cp.fg = p.exc;  break;
        case PT_DOT_STOP: case PT_DOT_RUN: case PT_DOT_CONN: case PT_DOT_WARN: case PT_DOT_ERR:
            linkDotLook(LD_STOP + (pr.tone - PT_DOT_STOP), cp.dot, cp.ring);
            break;
        default: break;
        }
    });
    return CDRF_SKIPDEFAULT;
}

static LRESULT CALLBACK propsHostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SIZE) {
        // Колонка значений тянется до края — в сабклассе списка (WM_SIZE).
        RECT rc;
        GetClientRect(h, &rc);
        const int top = dpiScale(4);              // как у дерева: воздух под полосой вкладки
        SetWindowPos(g_props, nullptr, 0, top, rc.right, std::max(0, int(rc.bottom) - top),
                     SWP_NOZORDER);
        return 0;
    }
    if (m == WM_ERASEBKGND) {
        eraseSurface(h, HDC(w));
        return 1;
    }
    if (m == WM_NOTIFY) {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->hwndFrom == g_props && nm->code == NM_CUSTOMDRAW)
            return propsCustomDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(l));
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createPropsPanel(HWND parent) {
    App& a = App::get();
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = propsHostProc;
        wc.hInstance = a.hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;            // фон — surface в WM_ERASEBKGND
        wc.lpszClassName = L"MBVPropsPanel";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_propsHost = CreateWindowExW(0, L"MBVPropsPanel", L"", WS_CHILD | WS_CLIPCHILDREN,
                                  0, 0, 10, 10, parent, nullptr, a.hInst, nullptr);
    // Пары «параметр — значение» без шапки и сетки: имя параметра
    // приглушённым цветом, значение — основным (см. NM_CUSTOMDRAW).
    g_props = CreateWindowExW(0, WC_LISTVIEWW, L"",
                              WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL |
                              LVS_NOSORTHEADER | LVS_NOCOLUMNHEADER,
                              0, 0, 10, 10, g_propsHost, HMENU(INT_PTR(640)), a.hInst, nullptr);
    ListView_SetExtendedListViewStyle(g_props, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    themeExplorer(g_props);
    applyFont(g_props);
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    c.iSubItem = 0;
    c.pszText = const_cast<wchar_t*>(L"Параметр");
    c.cx = dpiScale(152);                     // метка 152 px (§4.9)
    ListView_InsertColumn(g_props, 0, &c);
    c.iSubItem = 1;
    c.pszText = const_cast<wchar_t*>(L"Значение");
    c.cx = dpiScale(100);
    ListView_InsertColumn(g_props, 1, &c);
    g_lkProps.lastMinW = dpiScale(100);       // значение — остаток ширины
    listDecorate(g_props, &g_lkProps, dpiScale(20), false);
    return g_propsHost;
}

// ===========================================================================
//                     Периодическое обновление панелей
// ===========================================================================
// Тема сменилась: списки и дерево — на тему под новую палитру, фон и значки
// заново. (Полная перерисовка строк — через custom draw, он читает палитру.)
void panelsThemeChanged() {
    const Palette& p = palette();
    HWND lists[] = {g_grid, g_mon, g_evt, g_props};
    for (HWND h : lists) {
        if (!h) continue;
        themeExplorer(h);
        ListView_SetBkColor(h, p.surface);
        ListView_SetTextBkColor(h, p.surface);
        ListView_SetTextColor(h, p.text);
        if (HWND hh = ListView_GetHeader(h)) InvalidateRect(hh, nullptr, FALSE);
        InvalidateRect(h, nullptr, TRUE);
    }
    if (g_log) {
        themeExplorer(g_log);
        InvalidateRect(g_log, nullptr, TRUE);
    }
    if (g_tree) {
        themeExplorer(g_tree);
        TreeView_SetBkColor(g_tree, p.surface);
        TreeView_SetTextColor(g_tree, p.text);
        // Значки перекрашиваются при загрузке — список пересоздаём под палитру.
        if (HIMAGELIST il = loadIconStrip(IDR_TREE16, IDR_TREE32, 16, 32)) {
            HIMAGELIST old = TreeView_SetImageList(g_tree, il, TVSIL_NORMAL);
            if (old && old != il) ImageList_Destroy(old);
            TreeView_SetItemHeight(g_tree, dpiScale(28));
        }
        InvalidateRect(g_tree, nullptr, TRUE);
    }
    if (g_gridLabel) InvalidateRect(g_gridLabel, nullptr, FALSE);
    // Комбобоксы шапки: подтема «DarkMode_CFD» не задокументирована, но это
    // единственный способ получить тёмный комбобокс без своей отрисовки; на
    // системах без неё вызов безвреден.
    HWND combos[] = {g_cbFormat, g_cbOrder};
    for (HWND cb : combos) {
        if (!cb) continue;
        SetWindowTheme(cb, p.dark ? L"DarkMode_CFD" : L"CFD", nullptr);
        InvalidateRect(cb, nullptr, TRUE);
    }
    HWND hosts[] = {g_treeHost, g_gridHost, g_monHost, g_evtHost, g_logHost, g_propsHost};
    for (HWND h : hosts)
        if (h) InvalidateRect(h, nullptr, TRUE);
}

// Enter в дереве и в таблице. Главный цикл сообщений пропускает клавиши через
// IsDialogMessage (ради перехода по Tab), а тот превращает Enter в команду
// IDOK для главного окна — до дерева и до таблицы клавиша не доходила, и
// «Enter — свойства узла» из руководства не работал вовсе.
bool panelsPreTranslate(const MSG& msg) {
    if (msg.message != WM_KEYDOWN || msg.wParam != VK_RETURN) return false;
    if (GetKeyState(VK_CONTROL) & 0x8000 || GetKeyState(VK_MENU) & 0x8000) return false;
    const HWND f = GetFocus();
    if (f && f == g_tree) { cmdEditSelected(); return true; }
    if (f && f == g_grid) { gridEditSelected(); return true; }
    return false;
}

bool panelsWantDelete() {
    const HWND f = GetFocus();
    return f && (f == g_tree || f == g_grid);
}

void panelsTick() {
    App& a = App::get();

    // Итоги записей, отправленных из ячеек окна опроса.
    cellWritesTick();

    // Монитор обновляем только при появлении новых записей.
    const uint64_t seq = a.proj.traffic.totalSeq();
    if (seq != g_monLastSeq && g_dock.isVisible(g_panelMon)) {
        g_monLastSeq = seq;
        monitorRefresh();
    }
    // Журнал событий обновляем так же — только когда появилось новое.
    const uint64_t evtSeq = a.proj.events.lastSeq();
    if (evtSeq != g_evtLastSeq && g_dock.isVisible(g_panelEvents)) {
        g_evtLastSeq = evtSeq;
        eventsRefresh();
    }
    if (g_dock.isVisible(g_panelGrid)) {
        // Мастер мог записать в адрес, которого в таблице ещё не было —
        // пересобираем список строк, чтобы он появился сам, без перевыбора узла.
        const uint64_t seqNow = currentDefineSeq();
        if (seqNow != g_gridDefineSeq) {
            g_gridDefineSeq = seqNow;
            const int top = ListView_GetTopIndex(g_grid);
            gridEditCancel();
            gridBuildRows();
            ListView_SetItemCountEx(g_grid, int(g_rows.size()), LVSICF_NOSCROLL);
            listFitLastColumn(g_grid, &g_lkGrid);
            if (top > 0 && size_t(top) < g_rows.size()) ListView_EnsureVisible(g_grid, top, FALSE);
            treeRebuild();
        }
        gridRefresh(false);
    }
    if (g_dock.isVisible(g_panelProps)) propsRefresh();

    // Точки состояния каналов в дереве: состояние считаем на каждом тике (это
    // несколько атомиков), а дерево лишь перерисовываем — перестраивать его
    // ради точки незачем.
    const uint64_t now = nowMillis();
    {
        static std::wstring lastDots;
        std::wstring dots;
        {
            std::lock_guard g(a.proj.cfgMtx);
            for (const auto& l : a.proj.links)
                dots += fmt(L"%d:%d,", l.id, linkDotCompute(l.id, a.proj.statsFor(l.id), now));
        }
        if (dots != lastDots) {
            lastDots = dots;
            if (g_tree) InvalidateRect(g_tree, nullptr, FALSE);
            updateMenuState();
        }
    }

    // Состав дерева (число точек, записей, объектов у устройств) — раз в секунду.
    static uint64_t lastTree = 0;
    static std::wstring lastSig;
    if (now - lastTree > 1000) {
        lastTree = now;
        std::wstring sig;
        {
            std::lock_guard g(a.proj.cfgMtx);
            // Сколько у каждого устройства точек, записей и объектов: мастер
            // находит их сам во время обмена, и число в дереве должно меняться
            // вместе с ними, даже если выбран сейчас другой узел.
            for (const auto& dv : a.proj.devices) {
                std::lock_guard dg(dv->mtx);
                sig += fmt(L".%u,%u,%u,%u", unsigned(dv->iecPoints.size()),
                           unsigned(dv->mbusRecords.size()), unsigned(dv->bacObjects.size()),
                           unsigned(dv->eipPoints.size()));
            }
        }
        if (sig != lastSig) {
            lastSig = sig;
            treeRebuild();
            updateMenuState();
        }
    }
}

}  // namespace ui
