#include "ui.h"
#include "lumen.h"

#include <algorithm>
#include <cmath>

#include <objidl.h>
#include <shellscalingapi.h>
#include <windowsx.h>

using std::max;
using std::min;
#include <gdiplus.h>

namespace gp = Gdiplus;

namespace {

ULONG_PTR g_gdi = 0;
HINSTANCE g_instance = nullptr;
std::unique_ptr<gp::PrivateFontCollection> g_fonts;
constexpr int kShadow = 40;                            // room around a panel for its shadow

gp::Color color(uint32_t argb) { return gp::Color(argb); }

float scaleOf(HMONITOR monitor) {
    UINT x = 96, y = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    return float(x) / 96;
}

bool animationsOn() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on;
}

enum class Style { Title, Body, Label, Caption, Overline };

// Montserrat if its files are in the "fonts" folder, otherwise Segoe UI, as Lumen's font list says.
struct FontSet {
    std::unique_ptr<gp::Font> fonts[5];
    explicit FontSet(float scale) {
        struct Spec { float size; int weight; } specs[] = {{17, 600}, {14, 400}, {13, 500}, {12, 500}, {11, 600}};
        for (int i = 0; i < 5; ++i) fonts[i] = make(specs[i].size * scale, specs[i].weight);
    }
    static std::unique_ptr<gp::Font> make(float size, int weight) {
        struct Choice { const wchar_t* family; bool own; int style; };
        const Choice choices[] = {
            {weight >= 600 ? L"Montserrat SemiBold" : weight >= 500 ? L"Montserrat Medium" : L"Montserrat", true, gp::FontStyleRegular},
            {weight >= 600 ? L"Segoe UI Variable Text Semibold" : L"Segoe UI Variable Text", false, gp::FontStyleRegular},
            {weight >= 600 ? L"Segoe UI Semibold" : L"Segoe UI", false, gp::FontStyleRegular},
        };
        for (auto& c : choices) {
            if (c.own && !g_fonts) continue;
            gp::FontFamily family(c.family, c.own ? g_fonts.get() : nullptr);
            if (!family.IsAvailable()) continue;
            auto font = std::make_unique<gp::Font>(&family, size, c.style, gp::UnitPixel);
            if (font->IsAvailable()) return font;
        }
        return std::make_unique<gp::Font>(gp::FontFamily::GenericSansSerif(), size, gp::FontStyleRegular, gp::UnitPixel);
    }
    const gp::Font* get(Style s) const { return fonts[int(s)].get(); }
};

void roundRect(gp::GraphicsPath& path, gp::RectF r, float radius) {
    const float d = radius * 2;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

// Everything is drawn in Lumen's own pixel sizes; this scales it to the monitor.
class Canvas {
public:
    Canvas(int width, int height, float scale) : w(width), h(height), s(scale), fontSet(scale) {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        dc = CreateCompatibleDC(nullptr);
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        old = SelectObject(dc, bitmap);
        image = std::make_unique<gp::Bitmap>(w, h, w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        g = std::make_unique<gp::Graphics>(image.get());
        g->SetSmoothingMode(gp::SmoothingModeAntiAlias);
        g->SetPixelOffsetMode(gp::PixelOffsetModeHalf);
        g->SetTextRenderingHint(gp::TextRenderingHintAntiAlias);
        g->Clear(gp::Color(0));
    }
    ~Canvas() {
        g.reset();
        image.reset();
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    Canvas(const Canvas&) = delete;

    gp::RectF box(float x, float y, float width, float height) const { return {x * s, y * s, width * s, height * s}; }
    void fill(float x, float y, float width, float height, float radius, uint32_t argb) {
        gp::GraphicsPath path;
        roundRect(path, box(x, y, width, height), radius * s);
        gp::SolidBrush brush(color(argb));
        g->FillPath(&brush, &path);
    }
    void outline(float x, float y, float width, float height, float radius, uint32_t argb, float thick = 1) {
        gp::GraphicsPath path;
        const float half = thick / 2;
        roundRect(path, box(x + half, y + half, width - thick, height - thick), radius * s);
        gp::Pen pen(color(argb), thick * s);
        g->DrawPath(&pen, &path);
    }
    void dot(float x, float y, float size, uint32_t argb) {
        gp::SolidBrush brush(color(argb));
        g->FillEllipse(&brush, box(x, y, size, size));
    }
    void text(const std::wstring& t, float x, float y, float width, float height, Style style, uint32_t argb,
              gp::StringAlignment align = gp::StringAlignmentNear) {
        gp::StringFormat f(gp::StringFormat::GenericTypographic());
        f.SetAlignment(align);
        f.SetLineAlignment(gp::StringAlignmentCenter);
        f.SetTrimming(gp::StringTrimmingEllipsisCharacter);
        f.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsMeasureTrailingSpaces);
        gp::SolidBrush brush(color(argb));
        const auto r = box(x, y, width, height);
        g->DrawString(t.c_str(), INT(t.size()), fontSet.get(style), r, &f, &brush);
    }
    float measure(const std::wstring& t, Style style) {
        gp::RectF out;
        g->MeasureString(t.c_str(), INT(t.size()), fontSet.get(style), gp::PointF(0, 0), gp::StringFormat::GenericTypographic(), &out);
        return out.Width / s;
    }
    // Wrapped text. Returns the height it takes.
    float paragraph(const std::wstring& t, float x, float y, float width, Style style, uint32_t argb, bool draw) {
        gp::StringFormat f(gp::StringFormat::GenericTypographic());
        f.SetTrimming(gp::StringTrimmingEllipsisWord);
        const gp::RectF area = box(x, y, width, 200);
        gp::RectF used;
        g->MeasureString(t.c_str(), INT(t.size()), fontSet.get(style), area, &f, &used);
        if (draw) {
            gp::SolidBrush brush(color(argb));
            g->DrawString(t.c_str(), INT(t.size()), fontSet.get(style), area, &f, &brush);
        }
        return std::ceil(used.Height / s / 4) * 4;
    }
    // Lucide line icons, on their 24-unit grid.
    void icon(Icon which, float x, float y, float size, uint32_t argb) {
        if (which == Icon::None) return;
        const auto state = g->Save();
        g->TranslateTransform(x * s, y * s);
        g->ScaleTransform(size * s / 24, size * s / 24);
        gp::Pen pen(color(argb), 1.75f);
        pen.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
        pen.SetLineJoin(gp::LineJoinRound);
        auto line = [&](std::initializer_list<gp::PointF> p) { g->DrawLines(&pen, p.begin(), INT(p.size())); };
        auto rect = [&](float rx, float ry, float rw, float rh, float r) { gp::GraphicsPath p; roundRect(p, {rx, ry, rw, rh}, r); g->DrawPath(&pen, &p); };
        switch (which) {
            case Icon::Film:
                rect(3, 3, 18, 18, 2);
                line({{7, 3}, {7, 21}}); line({{17, 3}, {17, 21}}); line({{3, 12}, {21, 12}});
                line({{3, 7.5f}, {7, 7.5f}}); line({{3, 16.5f}, {7, 16.5f}}); line({{17, 7.5f}, {21, 7.5f}}); line({{17, 16.5f}, {21, 16.5f}});
                break;
            case Icon::Folder: {
                gp::GraphicsPath p;
                p.AddArc(2.f, 3.f, 4.f, 4.f, 180.f, 90.f);
                p.AddLine(4.f, 3.f, 7.9f, 3.f);
                p.AddLine(9.6f, 3.9f, 11.f, 6.f);
                p.AddArc(18.f, 6.f, 4.f, 4.f, 270.f, 90.f);
                p.AddArc(18.f, 16.f, 4.f, 4.f, 0.f, 90.f);
                p.AddArc(2.f, 16.f, 4.f, 4.f, 90.f, 90.f);
                p.CloseFigure();
                g->DrawPath(&pen, &p);
                break;
            }
            case Icon::Monitor: rect(2, 3, 20, 14, 2); line({{8, 21}, {16, 21}}); line({{12, 17}, {12, 21}}); break;
            case Icon::Window: rect(2, 4, 20, 16, 2); line({{2, 9}, {22, 9}}); line({{6, 4}, {6, 9}}); line({{10, 4}, {10, 9}}); break;
            case Icon::Settings:
                line({{20, 7}, {11, 7}}); line({{14, 17}, {5, 17}});
                g->DrawEllipse(&pen, 14.f, 14.f, 6.f, 6.f); g->DrawEllipse(&pen, 4.f, 4.f, 6.f, 6.f);
                break;
            case Icon::Power: line({{12, 2}, {12, 12}}); g->DrawArc(&pen, 3.f, 4.f, 18.f, 18.f, -45.f, 270.f); break;
            case Icon::Gamepad:
                rect(2, 6, 20, 12, 2);
                line({{6, 12}, {10, 12}}); line({{8, 10}, {8, 14}}); line({{15, 13}, {15.01f, 13}}); line({{18, 11}, {18.01f, 11}});
                break;
            case Icon::Back: line({{15, 18}, {9, 12}, {15, 6}}); break;
            case Icon::Chevron: line({{9, 18}, {15, 12}, {9, 6}}); break;
            case Icon::Check: line({{20, 6}, {9, 17}, {4, 12}}); break;
            default: break;
        }
        g->Restore(state);
    }
    // Lumen's panel: soft shadow, surface-1, hairline edge.
    void panel(float x, float y, float width, float height) {
        for (int i = 0; i < 20; ++i) {
            const float spread = 20 - i * 1.f;
            fill(x - spread + 4, y + 12 - spread + 4, width + spread * 2 - 8, height + spread * 2 - 8, 6 + spread, 0x06000000);
        }
        fill(x, y, width, height, 6, lumen::surface_1);
        outline(x, y, width, height, 6, lumen::border);
    }
    void show(HWND window, POINT at, BYTE alpha) {
        g->Flush();
        SIZE size{w, h};
        POINT zero{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
        UpdateLayeredWindow(window, nullptr, &at, &size, dc, &zero, 0, &blend, ULW_ALPHA);
    }

    const int w, h;
    const float s;

private:
    FontSet fontSet;
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ old{};
    void* bits{};
    std::unique_ptr<gp::Bitmap> image;
    std::unique_ptr<gp::Graphics> g;
};

// ---------------------------------------------------------------- popup

constexpr float kNoticeWidth = 320;
HWND g_notice = nullptr;
std::function<void()> g_noticeClick;

LRESULT CALLBACK noticeProc(HWND wnd, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_TIMER: KillTimer(wnd, 1); ShowWindow(wnd, SW_HIDE); return 0;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, g_noticeClick ? IDC_HAND : IDC_ARROW)); return TRUE;
        case WM_LBUTTONUP: {
            ShowWindow(wnd, SW_HIDE);
            if (auto click = g_noticeClick) click();
            return 0;
        }
    }
    return DefWindowProcW(wnd, m, wp, lp);
}

// ---------------------------------------------------------------- flyout

constexpr float kWidth = 320, kPad = 16;

struct Flyout {
    HWND window = nullptr;
    std::function<FlyoutContent()> source;
    FlyoutContent content;
    HMONITOR monitor = nullptr;
    POINT corner{};                                    // bottom right of the panel, in screen pixels
    struct Hit { RECT area; int row; };
    std::vector<Hit> hits;
    int hover = -1;
    bool keyboard = false;                             // show the focus ring only for keyboard use
    double opened = 0;
    bool animate = false;
    double closedAt = 0;
} g_fly;

float rowHeight(const Row& r) { return r.kind == Row::Overline ? 30.f : r.kind == Row::Primary ? 48.f : 44.f; }

void paintFlyout() {
    auto& f = g_fly;
    const float s = scaleOf(f.monitor);
    Canvas measure(4, 4, s);
    const auto& c = f.content;
    const float inner = kWidth - kPad * 2;
    const float problem = c.problem.empty() ? 0 : measure.paragraph(c.problem, 0, 0, inner, Style::Caption, 0, false) + 8;
    float height = kPad + 24 + 12 + 20 + 4 + 20 + problem + 12;
    for (auto& r : c.rows) height += rowHeight(r);
    height += kPad - 8;

    const int w = int((kWidth + kShadow * 2) * s), h = int((height + kShadow * 2) * s);
    Canvas canvas(w, h, s);
    const float x = kShadow, top = kShadow;
    canvas.panel(x, top, kWidth, height);
    float y = top + kPad;
    canvas.text(c.title, x + kPad, y, inner, 24, Style::Title, lumen::text);
    y += 24 + 12;
    canvas.dot(x + kPad, y + 6, 8, lightColor(c.light));
    canvas.text(c.status, x + kPad + 16, y, inner - 16, 20, Style::Label, lumen::text);
    y += 24;
    canvas.text(c.detail, x + kPad, y, inner, 20, Style::Body, lumen::text_muted);
    y += 20;
    if (problem > 0) { canvas.paragraph(c.problem, x + kPad, y + 8, inner, Style::Caption, lumen::text_muted, true); y += problem; }
    y += 12;

    f.hits.clear();
    for (int i = 0; i < int(c.rows.size()); ++i) {
        const Row& r = c.rows[i];
        const bool hot = f.hover == i && r.enabled;
        auto faded = [&](uint32_t argb) { return r.enabled ? argb : (argb & 0x00FFFFFF) | 0x66000000; };   // disabled = 40%
        if (r.kind == Row::Overline) {
            canvas.text(r.text, x + kPad, y + 10, inner, 14, Style::Overline, lumen::text_subtle);
        } else if (r.kind == Row::Primary) {
            canvas.fill(x + kPad, y, inner, 36, 4, faded(hot ? lumen::accent_hover : lumen::accent));
            const float wide = canvas.measure(r.text, Style::Label), side = canvas.measure(r.value, Style::Caption);
            const float left = x + kPad + (inner - wide - (r.value.empty() ? 0 : side + 12)) / 2;
            canvas.text(r.text, left, y, wide + 4, 36, Style::Label, faded(lumen::on_accent));
            canvas.text(r.value, left + wide + 12, y, side + 4, 36, Style::Caption, faded(lumen::on_accent));
            if (hot && f.keyboard) canvas.outline(x + kPad - 4, y - 4, inner + 8, 44, 6, 0xFF597F88, 2);
        } else {
            const float rx = x + 8, rw = kWidth - 16;
            if (r.selected) canvas.fill(rx, y, rw, 44, 4, lumen::accent_soft);
            if (hot) canvas.fill(rx, y, rw, 44, 4, lumen::surface_2);
            canvas.icon(r.icon, rx + 8, y + 12, 20, faded(lumen::text_muted));
            const float textLeft = rx + (r.icon == Icon::None ? 8 : 40);
            const float side = r.value.empty() ? 0 : min(140.f, canvas.measure(r.value, Style::Caption) + 4);
            const float right = rx + rw - 8 - (r.selected ? 24 : 0);
            canvas.text(r.text, textLeft, y, right - textLeft - (side > 0 ? side + 8 : 0), 44, Style::Body, faded(lumen::text));
            if (side > 0) canvas.text(r.value, right - side, y, side, 44, Style::Caption, faded(hot ? lumen::text_muted : lumen::text_subtle), gp::StringAlignmentFar);
            if (r.selected) canvas.icon(Icon::Check, rx + rw - 28, y + 14, 16, lumen::text);
            if (hot && f.keyboard) canvas.outline(rx, y, rw, 44, 4, 0xFF597F88, 2);
        }
        if (r.kind != Row::Overline && r.enabled)
            f.hits.push_back({{LONG((x + 8) * s), LONG(y * s), LONG((x + kWidth - 8) * s), LONG((y + rowHeight(r)) * s)}, i});
        y += rowHeight(r);
    }

    double t = 1;
    if (f.animate) {
        t = min(1.0, (nowMs() - f.opened) / 260);
        t = 1 - std::pow(1 - t, 3);                    // close to Lumen's ease
    }
    POINT at{f.corner.x - w + int(kShadow * s), f.corner.y - h + int(kShadow * s) + int((1 - t) * 8 * s)};
    canvas.show(f.window, at, BYTE(255 * t));
    if (t >= 1 && f.animate) { f.animate = false; KillTimer(f.window, 1); }
}

void runRow(int index) {
    if (index < 0 || index >= int(g_fly.content.rows.size())) return;
    const Row row = g_fly.content.rows[index];         // a copy: the action may replace the content
    if (!row.enabled || row.kind == Row::Overline) return;
    if (!row.staysOpen) closeFlyout();
    if (row.action) row.action();
    if (row.staysOpen) { g_fly.hover = -1; refreshFlyout(); }
}

int rowAt(LPARAM lp) {
    const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    for (auto& h : g_fly.hits) if (PtInRect(&h.area, p)) return h.row;
    return -1;
}

LRESULT CALLBACK flyoutProc(HWND wnd, UINT m, WPARAM wp, LPARAM lp) {
    auto& f = g_fly;
    switch (m) {
        case WM_ACTIVATE: if (LOWORD(wp) == WA_INACTIVE) closeFlyout(); return 0;
        case WM_TIMER: paintFlyout(); return 0;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, wnd, 0};
            TrackMouseEvent(&track);
            if (const int row = rowAt(lp); row != f.hover || f.keyboard) { f.hover = row; f.keyboard = false; paintFlyout(); }
            return 0;
        }
        case WM_MOUSELEAVE: if (!f.keyboard && f.hover >= 0) { f.hover = -1; paintFlyout(); } return 0;
        case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, f.hover >= 0 ? IDC_HAND : IDC_ARROW)); return TRUE;
        case WM_LBUTTONUP: runRow(rowAt(lp)); return 0;
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE) { closeFlyout(); return 0; }
            if (wp == VK_RETURN || wp == VK_SPACE) { runRow(f.hover); return 0; }
            const int step = wp == VK_DOWN || (wp == VK_TAB && GetKeyState(VK_SHIFT) >= 0) ? 1 : wp == VK_UP || wp == VK_TAB ? -1 : 0;
            if (!step || f.hits.empty()) return 0;
            int at = step > 0 ? -1 : int(f.hits.size());
            for (int i = 0; i < int(f.hits.size()); ++i) if (f.hits[i].row == f.hover) at = i;
            f.hover = f.hits[size_t(at + step + int(f.hits.size())) % f.hits.size()].row;
            f.keyboard = true;
            paintFlyout();
            return 0;
        }
    }
    return DefWindowProcW(wnd, m, wp, lp);
}

}  // namespace

uint32_t lightColor(Light light) {
    switch (light) {
        case Light::Good: return lumen::success;
        case Light::Warning: return lumen::warning;
        case Light::Bad: return lumen::danger;
        default: return lumen::text_subtle;
    }
}

void uiStart(HINSTANCE instance) {
    g_instance = instance;
    gp::GdiplusStartupInput input;
    gp::GdiplusStartup(&g_gdi, &input, nullptr);

    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::error_code e;
    auto fonts = std::make_unique<gp::PrivateFontCollection>();
    for (std::filesystem::directory_iterator it(std::filesystem::path(self).parent_path() / L"fonts", e), end; !e && it != end; it.increment(e))
        if (it->path().extension() == L".ttf") fonts->AddFontFile(it->path().c_str());
    if (fonts->GetFamilyCount() > 0) g_fonts = std::move(fonts);

    WNDCLASSW c{};
    c.hInstance = instance;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpfnWndProc = noticeProc;
    c.lpszClassName = L"ClipperNotice";
    RegisterClassW(&c);
    c.lpfnWndProc = flyoutProc;
    c.lpszClassName = L"ClipperFlyout";
    RegisterClassW(&c);
    g_notice = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ClipperNotice", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!GetEnvironmentVariableW(L"CLIPPER_VISIBLE_POPUP", nullptr, 0)) SetWindowDisplayAffinity(g_notice, WDA_EXCLUDEFROMCAPTURE);
    g_fly.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"ClipperFlyout", APP_NAME, WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
}

void uiStop() {
    DestroyWindow(g_notice);
    DestroyWindow(g_fly.window);
    g_fonts.reset();
    gp::GdiplusShutdown(g_gdi);
}

HICON trayIcon(Light light) {
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    gp::Bitmap image(size, size, PixelFormat32bppARGB);
    {
        gp::Graphics g(&image);
        g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(gp::PixelOffsetModeHalf);
        const float u = size / 16.f;
        // A ring that isn't quite closed, like a rewind arrow, around a status dot.
        gp::Pen ring(color(lumen::text), 1.6f * u);
        ring.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
        g.DrawArc(&ring, 1.6f * u, 1.6f * u, 12.8f * u, 12.8f * u, -60.f, 300.f);
        gp::SolidBrush dot(color(lightColor(light)));
        g.FillEllipse(&dot, 4.8f * u, 4.8f * u, 6.4f * u, 6.4f * u);
    }
    HICON icon = nullptr;
    image.GetHICON(&icon);
    return icon;
}

void showNotice(const Notice& n, HMONITOR monitor, std::function<void()> onClick) {
    const float s = scaleOf(monitor);
    MONITORINFO info{sizeof info};
    GetMonitorInfoW(monitor, &info);
    g_noticeClick = std::move(onClick);
    Canvas measure(4, 4, s);
    const float inner = kNoticeWidth - 32;
    const float body = n.text.empty() ? 0 : measure.paragraph(n.text, 0, 0, inner - 16, Style::Caption, 0, false) + 4;
    const float height = 16 + 20 + body + 16;
    Canvas canvas(int((kNoticeWidth + kShadow * 2) * s), int((height + kShadow * 2) * s), s);
    canvas.panel(kShadow, kShadow, kNoticeWidth, height);
    canvas.dot(kShadow + 16, kShadow + 22, 8, lightColor(n.light));
    canvas.text(n.title, kShadow + 32, kShadow + 16, inner - 16, 20, Style::Label, lumen::text);
    if (body > 0) canvas.paragraph(n.text, kShadow + 32, kShadow + 40, inner - 16, Style::Caption, lumen::text_muted, true);
    // Top right of the monitor being recorded, without animation, so it costs a game nothing.
    const POINT at{info.rcMonitor.right - canvas.w + int((kShadow - 16) * s), info.rcMonitor.top - int((kShadow - 16) * s)};
    canvas.show(g_notice, at, 255);
    SetWindowPos(g_notice, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(g_notice, 1, n.ms ? n.ms : n.light == Light::Good ? 2500 : 6000, nullptr);
}

void openFlyout(POINT anchor, std::function<FlyoutContent()> content, bool animate) {
    auto& f = g_fly;
    if (nowMs() - f.closedAt < 250) return;            // clicking the tray icon again closes it rather than reopening
    f.monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    const float s = scaleOf(f.monitor);
    MONITORINFO info{sizeof info};
    GetMonitorInfoW(f.monitor, &info);
    const LONG gap = LONG(8 * s), width = LONG(kWidth * s);
    f.corner.x = std::clamp(anchor.x + width / 2, info.rcWork.left + gap + width, info.rcWork.right - gap);
    f.corner.y = info.rcWork.bottom - gap;
    f.source = std::move(content);
    f.content = f.source();
    f.hover = -1;
    f.keyboard = false;
    f.animate = animate && animationsOn();
    f.opened = nowMs();
    paintFlyout();
    ShowWindow(f.window, SW_SHOW);
    SetForegroundWindow(f.window);
    if (f.animate) SetTimer(f.window, 1, 10, nullptr);
}

void refreshFlyout() {
    if (!flyoutOpen() || !g_fly.source) return;
    g_fly.content = g_fly.source();
    if (g_fly.hover >= int(g_fly.content.rows.size())) g_fly.hover = -1;
    paintFlyout();
}

void closeFlyout() {
    if (!flyoutOpen()) return;
    g_fly.closedAt = nowMs();
    KillTimer(g_fly.window, 1);
    ShowWindow(g_fly.window, SW_HIDE);
}

bool flyoutOpen() { return IsWindowVisible(g_fly.window); }
