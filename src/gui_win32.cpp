// VMA Extract, native Win32 GUI (MSYS2 UCRT64).
// Visual style follows LeanMD: same light/dark palettes, system UI font,
// panel header strips and a bottom status strip. Corners are square.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "vma.hpp"

namespace {

// ---------------------------------------------------------------- theme

// Same values as LeanMD's theme.h (0xRRGGBB).
struct Palette {
    uint32_t background, panel, text, muted, link, border, hover, code, selection, active, active_border;
};
const Palette kLight{0xfafafa, 0xf2f4f5, 0x1e1e1e, 0x696969, 0x0078aa, 0xe1e4e6,
                     0xe6e9eb, 0xeceef0, 0x0078d4, 0xdcecf4, 0xa9cde0};
const Palette kDark{0x1f1f1f, 0x181818, 0xebebeb, 0x9b9b9b, 0x7ecff0, 0x2b2b2b,
                    0x2a2a2a, 0x2b2d30, 0x458fea, 0x2f3a40, 0x3d4c54};

constexpr COLORREF nc(uint32_t rgb) { return ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff); }

uint32_t mix(uint32_t a, uint32_t b, int pctB) {
    auto ch = [&](int s) {
        int x = (a >> s) & 255, y = (b >> s) & 255;
        return uint32_t((x * (100 - pctB) + y * pctB) / 100) << s;
    };
    return ch(16) | ch(8) | ch(0);
}

int luminance(uint32_t rgb) {
    return int((((rgb >> 16) & 255) * 299 + ((rgb >> 8) & 255) * 587 + (rgb & 255) * 114) / 1000);
}

// ---------------------------------------------------------------- ids

enum : int {
    IDC_SRC = 101,
    IDC_BSRC,
    IDC_DST,
    IDC_BDST,
    IDC_SKIP,
    IDC_FORCE,
    IDC_EXTRACT,
    IDC_CANCEL,
    IDC_OPEN,
    IDC_LIST,
    IDC_LOG,
};

constexpr UINT WM_APP_LOG = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;
constexpr UINT_PTR TIMER_PROGRESS = 1;
const wchar_t* kMainClass = L"IcubeVmaExtractMain";
const wchar_t* kViewClass = L"IcubeVmaExtractView";
const wchar_t* kHotProp = L"VmaExtract.Hot";

struct DoneMsg {
    bool ok = false;
    bool cancelled = false;
    std::string err;
    vma::ExtractStats stats;
};

struct State {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    HFONT font = nullptr, bold = nullptr, mono = nullptr;
    HBRUSH bgBrush = nullptr, panelBrush = nullptr;
    HIMAGELIST rowHeight = nullptr;
    UINT dpi = 96;
    int textH = 16;

    bool dark = false, highContrast = false;
    Palette pal = kLight;

    // layout
    RECT rTop{}, rSrcLabel{}, rSrcField{}, rDstLabel{}, rDstField{}, rHdr1{}, rList{}, rHdr2{}, rLog{}, rStatus{},
        rProg{};

    bool skipHash = false, overwrite = false;
    std::wstring summary = L"Choose a VMA file, or drop one on this window.";
    bool summaryWarn = false;
    std::wstring status = L"Ready";
    bool statusStrong = false;
    bool showProgress = false;

    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> done{0};
    std::atomic<uint64_t> total{0};
    std::atomic<uint64_t> base{UINT64_MAX};  // first progress value (end of header)
    std::chrono::steady_clock::time_point started;

    bool haveHeader = false;
    vma::Header header;
    std::wstring headerPath;
    std::wstring lastDest;
} g;

int S(int v) { return MulDiv(v, int(g.dpi), 96); }
HWND C(int id) { return GetDlgItem(g.hwnd, id); }

// ---------------------------------------------------------------- text helpers

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

std::wstring getText(int id) {
    HWND h = C(id);
    int n = GetWindowTextLengthW(h);
    std::wstring s(size_t(n) + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize(size_t(n));
    size_t a = s.find_first_not_of(L" \t\"");
    size_t b = s.find_last_not_of(L" \t\"");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

void setText(int id, const std::wstring& s) { SetWindowTextW(C(id), s.c_str()); }

std::wstring toCrlf(const std::string& in) {
    std::wstring w = widen(in), out;
    out.reserve(w.size() + w.size() / 16);
    for (size_t i = 0; i < w.size(); ++i) {
        if (w[i] == L'\n' && (i == 0 || w[i - 1] != L'\r')) out += L'\r';
        out += w[i];
    }
    return out;
}

std::wstring formatDuration(double s) {
    if (s < 0) s = 0;
    long t = long(s + 0.5);
    wchar_t b[64];
    if (t >= 3600)
        swprintf(b, 64, L"%ldh %02ldm", t / 3600, (t / 60) % 60);
    else if (t >= 60)
        swprintf(b, 64, L"%ldm %02lds", t / 60, t % 60);
    else
        swprintf(b, 64, L"%lds", t);
    return b;
}

// ---------------------------------------------------------------- drawing helpers

void fill(HDC dc, const RECT& r, uint32_t rgb) {
    SetDCBrushColor(dc, nc(rgb));
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void frame(HDC dc, const RECT& r, uint32_t fillRgb, uint32_t edgeRgb) {
    fill(dc, r, edgeRgb);
    RECT in = r;
    InflateRect(&in, -1, -1);
    fill(dc, in, fillRgb);
}

void hline(HDC dc, int x0, int x1, int y, uint32_t rgb) { fill(dc, RECT{x0, y, x1, y + 1}, rgb); }

void drawText(HDC dc, const std::wstring& s, RECT r, uint32_t rgb, HFONT f, UINT flags) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, nc(rgb));
    HGDIOBJ old = SelectObject(dc, f);
    DrawTextW(dc, s.c_str(), -1, &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

uint32_t disabledInk() { return g.dark ? 0x555555 : 0xb4b4b4; }

// ---------------------------------------------------------------- theme state

void resolveTheme() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    g.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
    if (g.highContrast) {
        auto sys = [](int i) { return uint32_t(nc(GetSysColor(i))); };
        g.pal = {sys(COLOR_WINDOW),   sys(COLOR_BTNFACE),   sys(COLOR_WINDOWTEXT), sys(COLOR_GRAYTEXT),
                 sys(COLOR_HOTLIGHT), sys(COLOR_WINDOWTEXT), sys(COLOR_HIGHLIGHT), sys(COLOR_WINDOW),
                 sys(COLOR_HIGHLIGHT), sys(COLOR_HIGHLIGHT), sys(COLOR_WINDOWTEXT)};
        g.dark = luminance(g.pal.background) < 128;
        return;
    }
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    g.dark = light == 0;
    g.pal = g.dark ? kDark : kLight;
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&argb, &opaque))) g.pal.selection = argb & 0xffffff;
}

void applyCaption(HWND h) {
    BOOL d = g.dark && !g.highContrast;
    if (FAILED(DwmSetWindowAttribute(h, 20, &d, sizeof(d)))) DwmSetWindowAttribute(h, 19, &d, sizeof(d));
}

void makeFonts() {
    for (HFONT* f : {&g.font, &g.bold, &g.mono})
        if (*f) DeleteObject(*f);
    NONCLIENTMETRICSW m{};
    m.cbSize = sizeof(m);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, g.dpi)) {
        g.font = CreateFontIndirectW(&m.lfMenuFont);
        m.lfMenuFont.lfWeight = FW_SEMIBOLD;
        g.bold = CreateFontIndirectW(&m.lfMenuFont);
    } else {
        int h = -MulDiv(9, int(g.dpi), 72);
        g.font = CreateFontW(h, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g.bold = CreateFontW(h, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    }
    g.mono = CreateFontW(-MulDiv(9, int(g.dpi), 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                         CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    HDC dc = GetDC(g.hwnd);
    HGDIOBJ old = SelectObject(dc, g.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
    g.textH = tm.tmHeight;
}

void applyFonts() {
    EnumChildWindows(
        g.hwnd,
        [](HWND h, LPARAM) -> BOOL {
            SendMessageW(h, WM_SETFONT, WPARAM(GetDlgCtrlID(h) == IDC_LOG ? g.mono : g.font), TRUE);
            return TRUE;
        },
        0);
    HWND lv = C(IDC_LIST);
    if (g.rowHeight) ImageList_Destroy(g.rowHeight);
    g.rowHeight = ImageList_Create(1, g.textH + S(10), ILC_COLOR32, 1, 0);  // sets list row height
    ListView_SetImageList(lv, g.rowHeight, LVSIL_SMALL);
    int widths[] = {S(80), S(200), S(110), S(260)};
    for (int i = 0; i < 4; ++i) ListView_SetColumnWidth(lv, i, widths[i]);
    SendMessageW(C(IDC_LOG), EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(10), S(10)));
}

void applyTheme() {
    if (g.bgBrush) DeleteObject(g.bgBrush);
    if (g.panelBrush) DeleteObject(g.panelBrush);
    g.bgBrush = CreateSolidBrush(nc(g.pal.background));
    g.panelBrush = CreateSolidBrush(nc(g.pal.panel));

    const bool darkNative = g.dark && !g.highContrast;
    HWND lv = C(IDC_LIST);
    ListView_SetBkColor(lv, nc(g.pal.background));
    ListView_SetTextBkColor(lv, nc(g.pal.background));
    ListView_SetTextColor(lv, nc(g.pal.text));
    SetWindowTheme(lv, darkNative ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    SetWindowTheme(ListView_GetHeader(lv), darkNative ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
    for (int id : {IDC_LOG, IDC_SRC, IDC_DST}) SetWindowTheme(C(id), darkNative ? L"DarkMode_Explorer" : L"Explorer", nullptr);

    applyCaption(g.hwnd);
    SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RedrawWindow(g.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

// ---------------------------------------------------------------- layout and paint

void placeEdit(int id, const RECT& field) {
    int h = g.textH + 2;
    MoveWindow(C(id), field.left + S(9), field.top + (field.bottom - field.top - h) / 2,
               field.right - field.left - S(18), h, FALSE);
}

void layout() {
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    const int m = S(12), gap = S(8), fh = S(28), lw = S(84), bw = S(96), hh = S(30), sh = S(28);
    auto mv = [](int id, int x, int y, int w, int h) { MoveWindow(C(id), x, y, w, h, FALSE); };

    int y = m;
    int fieldW = std::max(S(120), W - 2 * m - lw - bw - gap);
    g.rSrcLabel = {m, y, m + lw, y + fh};
    g.rSrcField = {m + lw, y, m + lw + fieldW, y + fh};
    placeEdit(IDC_SRC, g.rSrcField);
    mv(IDC_BSRC, W - m - bw, y, bw, fh);
    y += fh + gap;
    g.rDstLabel = {m, y, m + lw, y + fh};
    g.rDstField = {m + lw, y, m + lw + fieldW, y + fh};
    placeEdit(IDC_DST, g.rDstField);
    mv(IDC_BDST, W - m - bw, y, bw, fh);
    y += fh + gap;
    mv(IDC_SKIP, m + lw, y, S(140), fh);
    mv(IDC_FORCE, m + lw + S(148), y, S(190), fh);
    int x = W - m - bw;
    mv(IDC_EXTRACT, x, y, bw, fh);
    x -= bw + gap;
    mv(IDC_CANCEL, x, y, bw, fh);
    x -= S(112) + gap;
    mv(IDC_OPEN, x, y, S(112), fh);
    y += fh + m;
    g.rTop = {0, 0, W, y};

    g.rStatus = {0, H - sh, W, H};
    g.rHdr1 = {0, y, W, y + hh};
    y += hh;
    int rest = std::max(S(120), int(g.rStatus.top) - y - hh);
    int listH = std::max(S(90), rest * 42 / 100);
    g.rList = {0, y, W, y + listH};
    mv(IDC_LIST, 0, y, W, listH);
    y += listH;
    g.rHdr2 = {0, y, W, y + hh};
    y += hh;
    g.rLog = {0, y, W, std::max(y + S(30), int(g.rStatus.top))};
    mv(IDC_LOG, 0, y, W, g.rLog.bottom - y);

    int pw = S(220);
    g.rProg = {W - m - pw, (g.rStatus.top + g.rStatus.bottom) / 2 - S(3) + 1, W - m,
               (g.rStatus.top + g.rStatus.bottom) / 2 + S(3) + 1};
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

void paintField(HDC dc, const RECT& r, int editId) {
    bool focus = GetFocus() == C(editId);
    bool enabled = IsWindowEnabled(C(editId));
    frame(dc, r, enabled ? g.pal.background : g.pal.panel, focus ? g.pal.muted : g.pal.border);
}

void paintStrip(HDC dc, const RECT& r, const std::wstring& title, const std::wstring& detail, bool warn) {
    fill(dc, r, g.pal.panel);
    hline(dc, r.left, r.right, r.top, g.pal.border);
    hline(dc, r.left, r.right, r.bottom - 1, g.pal.border);
    RECT t = r;
    t.left += S(12);
    t.right -= S(12);
    HDC m = dc;
    HGDIOBJ old = SelectObject(m, g.bold);
    SIZE sz{};
    GetTextExtentPoint32W(m, title.c_str(), int(title.size()), &sz);
    SelectObject(m, old);
    drawText(dc, title, t, g.pal.text, g.bold, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    t.left += sz.cx + S(12);
    if (t.right > t.left && !detail.empty())
        drawText(dc, detail, t, warn ? g.pal.link : g.pal.muted, g.font, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

void paintStatus(HDC dc) {
    const RECT& r = g.rStatus;
    fill(dc, r, g.pal.panel);
    hline(dc, r.left, r.right, r.top, g.pal.border);
    RECT t = r;
    t.left += S(12);
    t.right = g.showProgress ? g.rProg.left - S(16) : r.right - S(12);
    drawText(dc, g.status, t, g.statusStrong ? g.pal.text : g.pal.muted, g.font,
             DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    if (g.showProgress) {
        uint64_t d = g.done.load(), tot = g.total.load();
        fill(dc, g.rProg, g.dark ? 0x3a3a3a : 0xd9dde0);
        int w = tot ? int((g.rProg.right - g.rProg.left) * double(d) / double(tot)) : 0;
        if (w > 0) fill(dc, RECT{g.rProg.left, g.rProg.top, g.rProg.left + w, g.rProg.bottom}, g.pal.selection);
    }
}

void paint(HDC dc, const RECT& client) {
    fill(dc, client, g.pal.background);
    fill(dc, g.rTop, g.pal.panel);
    drawText(dc, L"VMA file", g.rSrcLabel, g.pal.text, g.font, DT_SINGLELINE | DT_VCENTER);
    drawText(dc, L"Destination", g.rDstLabel, g.pal.text, g.font, DT_SINGLELINE | DT_VCENTER);
    paintField(dc, g.rSrcField, IDC_SRC);
    paintField(dc, g.rDstField, IDC_DST);
    paintStrip(dc, g.rHdr1, L"Backup contents", g.summary, g.summaryWarn);
    paintStrip(dc, g.rHdr2, L"Log", L"", false);
    paintStatus(dc);
}

void onPaint(HWND h) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, std::max(1L, rc.right), std::max(1L, rc.bottom));
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    paint(mem, rc);
    BitBlt(screen, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
           ps.rcPaint.bottom - ps.rcPaint.top, mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

// Owner drawn push buttons and check boxes. Square, flat, LeanMD colours.
void drawButton(const DRAWITEMSTRUCT& it) {
    const Palette& c = g.pal;
    HDC dc = it.hDC;
    RECT r = it.rcItem;
    const int id = int(it.CtlID);
    const bool dis = it.itemState & ODS_DISABLED;
    const bool pressed = it.itemState & ODS_SELECTED;
    const bool focus = (it.itemState & ODS_FOCUS) && !(SendMessageW(it.hwndItem, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const bool hot = GetPropW(it.hwndItem, kHotProp) != nullptr;
    wchar_t label[128]{};
    GetWindowTextW(it.hwndItem, label, 128);

    fill(dc, r, c.panel);

    if (id == IDC_SKIP || id == IDC_FORCE) {
        const bool on = id == IDC_SKIP ? g.skipHash : g.overwrite;
        int side = S(14);
        RECT box{r.left, (r.top + r.bottom - side) / 2, r.left + side, (r.top + r.bottom - side) / 2 + side};
        if (on) {
            fill(dc, box, dis ? disabledInk() : c.selection);
            uint32_t ink = luminance(c.selection) > 150 ? 0x1e1e1e : 0xffffff;
            HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), nc(ink));
            HGDIOBJ op = SelectObject(dc, pen);
            MoveToEx(dc, box.left + S(3), box.top + S(7), nullptr);
            LineTo(dc, box.left + S(6), box.top + S(10));
            LineTo(dc, box.left + S(11), box.top + S(4));
            SelectObject(dc, op);
            DeleteObject(pen);
        } else {
            frame(dc, box, c.background, dis ? disabledInk() : hot ? c.text : c.muted);
        }
        RECT t = r;
        t.left = box.right + S(8);
        drawText(dc, label, t, dis ? disabledInk() : c.text, g.font, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (focus) {
            RECT f = t;
            HGDIOBJ old = SelectObject(dc, g.font);
            DrawTextW(dc, label, -1, &f, DT_SINGLELINE | DT_CALCRECT);
            SelectObject(dc, old);
            f.top = r.top + S(4);
            f.bottom = r.bottom - S(4);
            InflateRect(&f, S(3), 0);
            SetTextColor(dc, nc(c.text));
            DrawFocusRect(dc, &f);
        }
        return;
    }

    const bool primary = id == IDC_EXTRACT && !dis;
    uint32_t face, edge, ink;
    if (primary) {
        face = pressed ? mix(c.selection, 0x000000, 18) : hot ? mix(c.selection, 0xffffff, 12) : c.selection;
        edge = face;
        ink = luminance(face) > 150 ? 0x1e1e1e : 0xffffff;
    } else {
        face = dis ? c.panel : pressed ? c.active : hot ? c.hover : c.background;
        edge = dis ? c.border : hot || pressed ? c.muted : c.border;
        ink = dis ? disabledInk() : c.text;
    }
    frame(dc, r, face, edge);
    drawText(dc, label, r, ink, g.font, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
    if (focus) {
        RECT f = r;
        InflateRect(&f, -S(3), -S(3));
        SetTextColor(dc, nc(ink));
        SetBkColor(dc, nc(face));
        DrawFocusRect(dc, &f);
    }
}

LRESULT CALLBACK ButtonSubclass(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
        case WM_MOUSEMOVE:
            if (!GetPropW(h, kHotProp)) {
                SetPropW(h, kHotProp, HANDLE(1));
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            RemovePropW(h, kHotProp);
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_NCDESTROY:
            RemovePropW(h, kHotProp);
            RemoveWindowSubclass(h, ButtonSubclass, 1);
            break;
    }
    return DefSubclassProc(h, m, w, l);
}

// ---------------------------------------------------------------- state changes

void setSummary(const std::wstring& s, bool warn) {
    g.summary = s;
    g.summaryWarn = warn;
    InvalidateRect(g.hwnd, &g.rHdr1, FALSE);
}

void setStatus(const std::wstring& s, bool strong) {
    g.status = s;
    g.statusStrong = strong;
    InvalidateRect(g.hwnd, &g.rStatus, FALSE);
}

void appendLog(const std::wstring& line) {
    HWND h = C(IDC_LOG);
    int len = GetWindowTextLengthW(h);
    SendMessageW(h, EM_SETSEL, len, len);
    std::wstring s = line + L"\r\n";
    SendMessageW(h, EM_REPLACESEL, FALSE, LPARAM(s.c_str()));
}

void setRunning(bool on) {
    for (int id : {IDC_SRC, IDC_BSRC, IDC_DST, IDC_BDST, IDC_SKIP, IDC_FORCE, IDC_EXTRACT})
        EnableWindow(C(id), !on);
    EnableWindow(C(IDC_CANCEL), on);
    if (on) EnableWindow(C(IDC_OPEN), FALSE);
    InvalidateRect(g.hwnd, &g.rTop, FALSE);
}

std::wstring progressText() {
    uint64_t d = g.done.load(), t = g.total.load(), b = g.base.load();
    if (b == UINT64_MAX || d <= b) return L"Starting...";
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - g.started).count();
    // Rate and time left only once real data has moved, so a slow start
    // does not produce a silly estimate.
    double rate = (el > 2.0 && d - b >= (4u << 20)) ? double(d - b) / el : 0;
    wchar_t pct[32];
    swprintf(pct, 32, L"%.1f%%", t ? 100.0 * double(d) / double(t) : 0.0);
    std::wstring s = std::wstring(pct) + L"   " + widen(vma::formatBytes(d)) + L" of " + widen(vma::formatBytes(t));
    if (rate > 0) {
        s += L"   " + widen(vma::formatBytes(uint64_t(rate))) + L"/s";
        if (g.running && t > d) s += L"   about " + formatDuration(double(t - d) / rate) + L" left";
    }
    return s;
}

void clearContents() {
    g.haveHeader = false;
    ListView_DeleteAllItems(C(IDC_LIST));
}

void addRow(int index, const wchar_t* type, const std::wstring& name, const std::wstring& size,
            const std::wstring& file, LPARAM param) {
    HWND lv = C(IDC_LIST);
    LVITEMW it{};
    it.mask = LVIF_TEXT | LVIF_PARAM;
    it.iItem = index;
    it.pszText = const_cast<wchar_t*>(type);
    it.lParam = param;
    int row = ListView_InsertItem(lv, &it);
    ListView_SetItemText(lv, row, 1, const_cast<wchar_t*>(name.c_str()));
    ListView_SetItemText(lv, row, 2, const_cast<wchar_t*>(size.c_str()));
    ListView_SetItemText(lv, row, 3, const_cast<wchar_t*>(file.c_str()));
}

bool inspect(bool quiet) {
    std::wstring src = getText(IDC_SRC);
    clearContents();
    if (src.empty()) {
        setSummary(L"Choose a VMA file, or drop one on this window.", false);
        if (!quiet) MessageBoxW(g.hwnd, L"Choose a VMA file first.", L"VMA Extract", MB_ICONINFORMATION);
        return false;
    }
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::string err;
    bool ok = vma::readHeader(vma::fs::path(src), !g.skipHash, g.header, err);
    SetCursor(old);
    if (!ok) {
        setSummary(L"Cannot read backup: " + widen(err), true);
        if (!quiet) MessageBoxW(g.hwnd, widen(err).c_str(), L"VMA Extract", MB_ICONERROR);
        return false;
    }
    g.haveHeader = true;
    g.headerPath = src;

    uint64_t diskTotal = 0;
    for (auto& d : g.header.devices) diskTotal += d.size;
    const bool bad = g.header.md5 == vma::Md5State::Mismatch;
    const wchar_t* md5 = g.header.md5 == vma::Md5State::Ok ? L"Header MD5 OK"
                         : bad                             ? L"Header MD5 MISMATCH"
                                                           : L"Header MD5 not checked";
    setSummary(L"Created " + widen(vma::formatTime(g.header.ctime)) + L"   " + md5 + L"   " +
                   widen(vma::formatBytes(g.header.fileSize)) +
                   (g.header.compression.empty() ? L" file, " : L" " + widen(g.header.compression) + L" file, ") + widen(vma::formatBytes(diskTotal)) +
                   L" of disks   UUID " + widen(vma::uuidToString(g.header.uuid)),
               bad);

    int row = 0;
    for (auto& d : g.header.devices)
        addRow(row++, L"Disk", widen(d.name), widen(vma::formatBytes(d.size)), widen(d.fileName), -1);
    for (size_t i = 0; i < g.header.configs.size(); ++i) {
        auto& c = g.header.configs[i];
        addRow(row++, L"Config", widen(c.name), widen(vma::formatBytes(c.data.size())), widen(c.fileName),
               LPARAM(i));
    }
    setStatus(g.header.configs.empty() ? L"Ready" : L"Ready. Double-click a config file to view it.", false);
    if (bad && !quiet)
        MessageBoxW(g.hwnd,
                    L"The header checksum does not match. The backup may be damaged.\n\n"
                    L"Tick \"Skip MD5 checks\" if you want to try extracting it anyway.",
                    L"VMA Extract", MB_ICONWARNING);
    return true;
}

// ---------------------------------------------------------------- config viewer

LRESULT CALLBACK ViewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            MoveWindow(GetDlgItem(h, 1), 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
            SetTextColor(HDC(wp), nc(g.pal.text));
            SetBkColor(HDC(wp), nc(g.pal.background));
            return LRESULT(g.bgBrush);
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect(HDC(wp), &rc, g.bgBrush);
            return 1;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void viewConfig(size_t index) {
    if (!g.haveHeader || index >= g.header.configs.size()) return;
    auto& c = g.header.configs[index];
    std::wstring title = widen(c.name) + L"  |  VMA Extract";
    HWND w = CreateWindowExW(0, kViewClass, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, S(720),
                             S(520), g.hwnd, nullptr, g.inst, nullptr);
    applyCaption(w);
    HWND e = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY |
                                 ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                             0, 0, 0, 0, w, HMENU(1), g.inst, nullptr);
    SetWindowTheme(e, g.dark && !g.highContrast ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    SendMessageW(e, WM_SETFONT, WPARAM(g.mono), FALSE);
    SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(12), S(12)));
    SendMessageW(e, EM_SETLIMITTEXT, 0, 0);
    SetWindowTextW(e, toCrlf(c.data).c_str());
    ShowWindow(w, SW_SHOW);
}

// ---------------------------------------------------------------- pickers and actions

std::wstring pickPath(bool folder, const std::wstring& initial) {
    std::wstring result;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                reinterpret_cast<void**>(&dlg))))
        return result;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    opts |= folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST;
    dlg->SetOptions(opts);
    if (folder) {
        dlg->SetTitle(L"Choose the destination folder");
    } else {
        COMDLG_FILTERSPEC types[] = {{L"VMA backups (*.vma, *.vma.zst, *.vma.gz)", L"*.vma;*.vma.zst;*.vma.gz"},
                                     {L"All files (*.*)", L"*.*"}};
        dlg->SetFileTypes(2, types);
        dlg->SetTitle(L"Choose a VMA backup");
    }
    if (!initial.empty()) {
        std::error_code ec;
        vma::fs::path p(initial);
        if (!vma::fs::is_directory(p, ec)) p = p.parent_path();
        IShellItem* item = nullptr;
        if (!p.empty() && vma::fs::is_directory(p, ec) &&
            SUCCEEDED(SHCreateItemFromParsingName(p.wstring().c_str(), nullptr, IID_IShellItem,
                                                  reinterpret_cast<void**>(&item)))) {
            dlg->SetFolder(item);
            item->Release();
        }
    }
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                result = p;
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

void sourceChosen(const std::wstring& path) {
    setText(IDC_SRC, path);
    if (getText(IDC_DST).empty()) {
        vma::fs::path p(path);
        setText(IDC_DST, vma::defaultDestination(p).wstring());
    }
    inspect(false);
}

// Reads a path typed or pasted into the VMA file field. Quiet mode reports
// problems in the Backup contents strip instead of a message box.
void sourceEdited(bool quiet) {
    if (g.running) return;
    std::wstring src = getText(IDC_SRC);
    if (src.empty() || (g.haveHeader && src == g.headerPath)) return;
    if (getText(IDC_DST).empty()) {
        vma::fs::path p(src);
        setText(IDC_DST, vma::defaultDestination(p).wstring());
    }
    inspect(quiet);
}

void startExtract() {
    if (g.running) return;
    std::wstring src = getText(IDC_SRC), dst = getText(IDC_DST);
    if (src.empty() || dst.empty()) {
        MessageBoxW(g.hwnd, L"Choose a VMA file and a destination folder first.", L"VMA Extract", MB_ICONINFORMATION);
        return;
    }
    if (!g.haveHeader || g.headerPath != src) inspect(true);

    vma::ExtractOptions opt;
    opt.source = vma::fs::path(src);
    opt.destination = vma::fs::path(dst);
    opt.verifyMd5 = !g.skipHash;
    opt.overwrite = g.overwrite;

    setText(IDC_LOG, L"");
    appendLog(L"Extracting " + src);
    appendLog(L"Into " + dst);
    g.lastDest = dst;
    g.cancel = false;
    g.done = 0;
    g.total = 0;
    g.base = UINT64_MAX;
    g.started = std::chrono::steady_clock::now();
    g.running = true;
    g.showProgress = true;
    setRunning(true);
    setStatus(L"Starting...", true);
    SetTimer(g.hwnd, TIMER_PROGRESS, 250, nullptr);

    if (g.worker.joinable()) g.worker.join();
    HWND hwnd = g.hwnd;
    g.worker = std::thread([hwnd, opt]() {
        vma::Callbacks cb;
        cb.log = [hwnd](const std::string& s) { PostMessageW(hwnd, WM_APP_LOG, 0, LPARAM(new std::wstring(widen(s)))); };
        cb.progress = [](uint64_t d, uint64_t t) {
            if (g.base.load() == UINT64_MAX) g.base = d;
            g.done = d;
            g.total = t;
        };
        cb.cancelled = []() { return g.cancel.load(); };
        auto* r = new DoneMsg;
        r->ok = vma::extract(opt, cb, r->stats, r->err);
        r->cancelled = g.cancel.load();
        PostMessageW(hwnd, WM_APP_DONE, 0, LPARAM(r));
    });
}

void finishExtract(DoneMsg* r) {
    KillTimer(g.hwnd, TIMER_PROGRESS);
    if (g.worker.joinable()) g.worker.join();
    g.running = false;
    setRunning(false);
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - g.started).count();
    if (r->ok) {
        EnableWindow(C(IDC_OPEN), TRUE);
        appendLog(L"Extraction complete.");
        setStatus(L"Extraction complete   " + widen(vma::formatBytes(g.total.load())) + L" read in " +
                      formatDuration(el),
                  true);
    } else if (r->cancelled) {
        appendLog(L"Cancelled. Files written so far are incomplete.");
        g.showProgress = false;
        setStatus(L"Cancelled", false);
    } else {
        appendLog(L"Error: " + widen(r->err));
        g.showProgress = false;
        setStatus(L"Failed: " + widen(r->err), true);
        MessageBoxW(g.hwnd, widen(r->err).c_str(), L"VMA Extract", MB_ICONERROR);
    }
    delete r;
}

// ---------------------------------------------------------------- creation

void createControls() {
    auto mk = [](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, g.hwnd, HMENU(INT_PTR(id)),
                               g.inst, nullptr);
    };
    mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_SRC);
    mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_DST);
    struct B {
        int id;
        const wchar_t* text;
        bool disabled;
    } buttons[] = {{IDC_BSRC, L"Browse...", false}, {IDC_BDST, L"Browse...", false},
                   {IDC_SKIP, L"Skip MD5 checks", false}, {IDC_FORCE, L"Overwrite existing files", false},
                   {IDC_OPEN, L"Open folder", true},
                   {IDC_CANCEL, L"Cancel", true},        {IDC_EXTRACT, L"Extract", false}};
    for (auto& b : buttons) {
        HWND h = mk(L"BUTTON", b.text, WS_TABSTOP | BS_OWNERDRAW | (b.disabled ? WS_DISABLED : 0), b.id);
        SetWindowSubclass(h, ButtonSubclass, 1, 0);
    }

    HWND lv = mk(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, IDC_LIST);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Type", L"Name in backup", L"Size", L"Output file"};
    for (int i = 0; i < 4; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = i == 2 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        col.pszText = const_cast<wchar_t*>(cols[i]);
        col.cx = 100;
        ListView_InsertColumn(lv, i, &col);
    }

    HWND log = mk(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, IDC_LOG);
    SendMessageW(log, EM_SETLIMITTEXT, 0, 0);
}

LRESULT listCustomDraw(NMLVCUSTOMDRAW* cd) {
    switch (cd->nmcd.dwDrawStage) {
        case CDDS_PREPAINT:
            return CDRF_NOTIFYITEMDRAW;
        case CDDS_ITEMPREPAINT: {
            bool selected = ListView_GetItemState(cd->nmcd.hdr.hwndFrom, int(cd->nmcd.dwItemSpec), LVIS_SELECTED);
            bool config = cd->nmcd.lItemlParam >= 0;
            if (selected && !g.highContrast) {
                cd->nmcd.uItemState &= ~(CDIS_SELECTED | CDIS_FOCUS);
                cd->clrTextBk = nc(g.pal.active);
                cd->clrText = nc(g.pal.text);
            } else if (!selected) {
                cd->clrTextBk = nc(g.pal.background);
                cd->clrText = nc(config ? g.pal.muted : g.pal.text);
            }
            return CDRF_DODEFAULT;
        }
    }
    return CDRF_DODEFAULT;
}

LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g.hwnd = h;
            g.dpi = GetDpiForWindow(h);
            resolveTheme();
            makeFonts();
            createControls();
            applyFonts();
            applyTheme();
            DragAcceptFiles(h, TRUE);
            return 0;
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize.x = S(760);
            mm->ptMinTrackSize.y = S(560);
            return 0;
        }
        case WM_DPICHANGED: {
            g.dpi = HIWORD(wp);
            makeFonts();
            applyFonts();
            auto* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (lp && (lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0 ||
                       lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"WindowsThemeElement") == 0)) {
                resolveTheme();
                applyTheme();
            }
            return 0;
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            resolveTheme();
            applyTheme();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            onPaint(h);
            return 0;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HWND ctl = HWND(lp);
            bool enabled = IsWindowEnabled(ctl);
            bool field = ctl == C(IDC_SRC) || ctl == C(IDC_DST);
            uint32_t bg = field && !enabled ? g.pal.panel : g.pal.background;
            SetTextColor(HDC(wp), nc(enabled ? g.pal.text : g.pal.muted));
            SetBkColor(HDC(wp), nc(bg));
            return LRESULT(bg == g.pal.panel ? g.panelBrush : g.bgBrush);
        }
        case WM_DRAWITEM:
            drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
            return TRUE;
        case WM_DROPFILES: {
            HDROP drop = HDROP(wp);
            wchar_t buf[32768];
            if (!g.running && DragQueryFileW(drop, 0, buf, 32768)) {
                std::error_code ec;
                if (vma::fs::is_directory(vma::fs::path(buf), ec))
                    setText(IDC_DST, buf);
                else
                    sourceChosen(buf);
            }
            DragFinish(drop);
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp), code = HIWORD(wp);
            if ((id == IDC_SRC || id == IDC_DST) && (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
                InvalidateRect(h, id == IDC_SRC ? &g.rSrcField : &g.rDstField, FALSE);
                // A typed or pasted path is read when the field loses focus.
                if (id == IDC_SRC && code == EN_KILLFOCUS) sourceEdited(true);
                return 0;
            }
            if (code != BN_CLICKED && code != BN_DOUBLECLICKED) return 0;
            switch (id) {
                case IDC_SKIP:
                case IDC_FORCE:
                    (id == IDC_SKIP ? g.skipHash : g.overwrite) ^= true;
                    InvalidateRect(C(id), nullptr, FALSE);
                    if (id == IDC_SKIP && !g.running && !getText(IDC_SRC).empty()) inspect(true);
                    break;
                case IDC_BSRC: {
                    std::wstring p = pickPath(false, getText(IDC_SRC));
                    if (!p.empty()) sourceChosen(p);
                    break;
                }
                case IDC_BDST: {
                    std::wstring start = getText(IDC_DST);
                    if (start.empty()) start = getText(IDC_SRC);
                    std::wstring p = pickPath(true, start);
                    if (!p.empty()) setText(IDC_DST, p);
                    break;
                }
                case IDOK:  // Enter, routed here by IsDialogMessage
                    if (GetFocus() == C(IDC_SRC)) sourceEdited(false);
                    break;
                case IDC_EXTRACT:
                    startExtract();
                    break;
                case IDC_CANCEL:
                    if (g.running) {
                        g.cancel = true;
                        setStatus(L"Cancelling...", true);
                    }
                    break;
                case IDC_OPEN:
                    if (!g.lastDest.empty())
                        ShellExecuteW(h, L"explore", g.lastDest.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == IDC_LIST && nm->code == NM_CUSTOMDRAW)
                return listCustomDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(lp));
            if (nm->idFrom == IDC_LIST && nm->code == NM_DBLCLK) {
                auto* ia = reinterpret_cast<NMITEMACTIVATE*>(lp);
                if (ia->iItem >= 0) {
                    LVITEMW it{};
                    it.mask = LVIF_PARAM;
                    it.iItem = ia->iItem;
                    ListView_GetItem(C(IDC_LIST), &it);
                    if (it.lParam >= 0) viewConfig(size_t(it.lParam));
                }
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == TIMER_PROGRESS) setStatus(progressText(), true);
            return 0;
        case WM_APP_LOG: {
            auto* s = reinterpret_cast<std::wstring*>(lp);
            appendLog(*s);
            delete s;
            return 0;
        }
        case WM_APP_DONE:
            finishExtract(reinterpret_cast<DoneMsg*>(lp));
            return 0;
        case WM_CLOSE:
            if (g.running) {
                if (MessageBoxW(h, L"An extraction is running. Stop it and exit?", L"VMA Extract",
                                MB_ICONQUESTION | MB_YESNO) != IDYES)
                    return 0;
                g.cancel = true;
                if (g.worker.joinable()) g.worker.join();
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            if (g.worker.joinable()) {
                g.cancel = true;
                g.worker.join();
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g.inst = inst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    auto loadIcon = [inst](int metric) {
        HANDLE i = LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetrics(metric),
                              GetSystemMetrics(metric), LR_DEFAULTCOLOR);
        return i ? static_cast<HICON>(i) : LoadIcon(nullptr, IDI_APPLICATION);
    };
    HICON icon = loadIcon(SM_CXICON), iconSm = loadIcon(SM_CXSMICON);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = icon;
    wc.hIconSm = iconSm;
    wc.lpszClassName = kMainClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW vc{};
    vc.cbSize = sizeof(vc);
    vc.lpfnWndProc = ViewProc;
    vc.hInstance = inst;
    vc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    vc.hIcon = icon;
    vc.hIconSm = iconSm;
    vc.lpszClassName = kViewClass;
    RegisterClassExW(&vc);

    UINT dpi = GetDpiForSystem();
    HWND h = CreateWindowExW(0, kMainClass, L"VMA Extract  |  ICUBEDEV CGY", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(900, int(dpi), 96), MulDiv(720, int(dpi), 96),
                             nullptr, nullptr, inst, nullptr);
    if (!h) return 1;

    // "vmaextract-gui.exe backup.vma", or a file dragged onto the exe icon.
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) sourceChosen(argv[1]);
    if (argv) LocalFree(argv);

    ShowWindow(h, show);
    UpdateWindow(h);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(h, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    CoUninitialize();
    return int(m.wParam);
}
