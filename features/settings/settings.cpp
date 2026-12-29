#include "settings.h"

#include <windowsx.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cwchar>
#include <functional>
#include <vector>
#include <string>

using Microsoft::WRL::ComPtr;

Settings g_settings;

namespace {

struct Page { const wchar_t* name; const wchar_t* glyph; UINT32 color; };
const Page kPageList[] = {
    { L"General",          L"\xE713", 0x8E8E93 },
    { L"Display",      L"\xE790", 0x5856D6 },
    { L"Music & Lyrics", L"\xE8D6", 0xFF2D55 },
    { L"File Shelf",      L"\xE8B7", 0xF5A623 },
    { L"Battery",       L"\xE83F", 0x34C759 },
};

// Fitur baru cukup menambah satu baris di sini
enum class Kind { Toggle, Segment, Stepper, Style };
struct Option {
    int page;
    Kind kind;
    const wchar_t* key;
    const wchar_t* title;
    const wchar_t* note;
    int Settings::* value;
    const wchar_t* first;    // label pilihan untuk Segment
    const wchar_t* second;
};
const Option kOptions[] = {
    { 0, Kind::Toggle,  L"startup",  L"Run on login", L"Automatically start when PC turns on", &Settings::startup },
    { 0, Kind::Segment, L"click",     L"Open notch", L"How to open the island", &Settings::click, L"Touch", L"Click" },
    { 1, Kind::Style,   L"floating", L"Notch style", L"", &Settings::floating },
    { 1, Kind::Segment, L"theme",   L"Theme", L"", &Settings::light, L"Dark", L"Light" },
    { 1, Kind::Stepper, L"opacity",    L"Notch density", L"The smaller the more transparent", &Settings::opacity },
    { 1, Kind::Segment, L"fast",    L"Animation speed", L"", &Settings::fast, L"Normal", L"Fast" },
    { 1, Kind::Toggle,  L"dots",    L"Page dots", L"Indicator below the island", &Settings::dots },
    { 1, Kind::Toggle,  L"idle",     L"Idle animation", L"When idle, show the clock", &Settings::idle },
    { 2, Kind::Toggle,  L"lyrics",    L"Show lyrics", L"Next to the song title", &Settings::lyrics },
    { 2, Kind::Toggle,  L"color",    L"Color by album", L"Accent follows the album cover", &Settings::albumColor },
    { 3, Kind::Toggle,  L"shelf",      L"File shelf", L"Drag files to the island to save them", &Settings::shelf },
    { 4, Kind::Toggle,  L"battery",  L"Battery notification", L"When the charger is plugged in or unplugged", &Settings::battery },
};
constexpr float kWidth = 660, kHeight = 476, kSide = 190;

struct Hit { D2D1_RECT_F area; std::function<void()> action; };
std::vector<Hit> g_hits;  // diisi ulang setiap menggambar
int g_page = 1;

HWND g_window;
ComPtr<ID3D11Device> g_d3d;
ComPtr<IDXGISwapChain1> g_swap;
ComPtr<ID2D1DeviceContext> g_dc;
ComPtr<IDCompositionDevice> g_comp;
ComPtr<IDCompositionTarget> g_target;
ComPtr<IDCompositionVisual> g_visual;
bool g_hoverButtons = false;
ComPtr<IDWriteFactory> g_dwrite;
ComPtr<IDWriteTextFormat> g_head, g_text, g_note, g_icon;

std::wstring IniPath() {
    wchar_t dir[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return std::wstring(dir) + L"\\Akasha.ini";
}

void ApplyStartup() {
    const wchar_t* runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, runKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (g_settings.startup) {
        wchar_t exe[MAX_PATH] = L"";
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring quoted = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(key, L"Akasha", 0, REG_SZ, reinterpret_cast<const BYTE*>(quoted.c_str()),
            static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"Akasha");
    }
    RegCloseKey(key);
}

void Save() {
    const std::wstring path = IniPath();
    for (const Option& o : kOptions)
        WritePrivateProfileStringW(L"set", o.key, std::to_wstring(g_settings.*o.value).c_str(), path.c_str());
}

// Blur di belakang jendela. API ini tidak resmi, tapi ada di Windows 10 dan 11.
void ApplyGlass() {
    struct Accent { int state; int flags; DWORD color; int animation; };
    struct Data { int attribute; void* data; SIZE_T size; };
    using Fn = BOOL(WINAPI*)(HWND, Data*);
    auto set = reinterpret_cast<Fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute")));
    if (set) {
        // warna AABBGGRR: tint tipis supaya blur-nya kelihatan
        Accent accent = { 4 /* acrylic */, 2, g_settings.light ? 0x70F5F3F3u : 0x70201A1Au, 0 };
        Data data = { 19 /* WCA_ACCENT_POLICY */, &accent, sizeof(accent) };
        set(g_window, &data);
    }
    const int round = 2;  // sudut bulat (Windows 11)
    DwmSetWindowAttribute(g_window, 33, &round, sizeof(round));
}

void ReleaseGraphics() {
    g_visual.Reset();
    g_target.Reset();
    g_comp.Reset();
    g_dc.Reset();
    g_swap.Reset();
    g_d3d.Reset();
}

bool CreateGraphics() {
    RECT rc;
    GetClientRect(g_window, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return false;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr)))
        return false;

    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(g_d3d.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = rc.right;
    desc.Height = rc.bottom;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(factory->CreateSwapChainForComposition(g_d3d.Get(), &desc, nullptr, &g_swap))) return false;

    ComPtr<ID2D1Factory1> d2d;
    ComPtr<ID2D1Device> device;
    ComPtr<IDXGISurface> surface;
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) ||
        FAILED(d2d->CreateDevice(dxgi.Get(), &device)) ||
        FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g_dc)) ||
        FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    D2D1_BITMAP_PROPERTIES1 props = {};
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    props.dpiX = props.dpiY = 96.0f;
    props.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    if (FAILED(g_dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bitmap))) return false;
    g_dc->SetTarget(bitmap.Get());
    g_dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    if (FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&g_comp))) ||
        FAILED(g_comp->CreateTargetForHwnd(g_window, TRUE, &g_target)) ||
        FAILED(g_comp->CreateVisual(&g_visual))) return false;
    g_visual->SetContent(g_swap.Get());
    g_target->SetRoot(g_visual.Get());
    return SUCCEEDED(g_comp->Commit());
}

float DpiScale() { return GetDpiForWindow(g_window) / 96.0f; }

// Isi diperbesar dan diletakkan di tengah saat jendela di-maximize
void Layout(float& scale, float& x, float& y) {
    RECT rc;
    GetClientRect(g_window, &rc);
    const float dpi = DpiScale();
    const float w = rc.right / dpi, h = rc.bottom / dpi;
    float zoom = w / kWidth < h / kHeight ? w / kWidth : h / kHeight;
    zoom = zoom > 1.6f ? 1.6f : (zoom < 1.0f ? 1.0f : zoom);
    scale = zoom * dpi;
    x = (rc.right - kWidth * scale) / 2;
    y = (rc.bottom - kHeight * scale) / 2;
}

// Tombol ala macOS: 0 tutup, 1 minimize, 2 maximize. Koordinat pada skala 100%.
D2D1_POINT_2F ButtonCenter(int i) { return D2D1::Point2F(22.0f + i * 21.0f, 22.0f); }

int ButtonAt(float px, float py) {
    for (int i = 0; i < 3; ++i) {
        const float dx = px / DpiScale() - ButtonCenter(i).x, dy = py / DpiScale() - ButtonCenter(i).y;
        if (dx * dx + dy * dy <= 81) return i;
    }
    return -1;
}

void Set(int Settings::* member, int value) {
    g_settings.*member = value;
    Save();
    if (member == &Settings::startup) ApplyStartup();
    if (member == &Settings::light) ApplyGlass();
}

void Paint() {
    if (!g_dc && !CreateGraphics()) {
        ReleaseGraphics();
        return;
    }
    ComPtr<ID2D1SolidColorBrush> brush;
    g_dc->BeginDraw();
    g_dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    const bool light = g_settings.light;
    if (SUCCEEDED(g_dc->CreateSolidColorBrush(D2D1::ColorF(0), &brush))) {
        auto fill = [&](D2D1_RECT_F r, float radius, UINT32 color, float alpha) {
            brush->SetColor(D2D1::ColorF(color, alpha));
            g_dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush.Get());
        };
        auto text = [&](const wchar_t* t, IDWriteTextFormat* font, D2D1_RECT_F r, UINT32 color) {
            brush->SetColor(D2D1::ColorF(color));
            g_dc->DrawText(t, static_cast<UINT32>(wcslen(t)), font, r, brush.Get());
        };
        float scale, ox, oy;
        Layout(scale, ox, oy);
        g_dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(ox, oy));

        const UINT32 ink = light ? 0x111111 : 0xFFFFFF, dim = light ? 0x55555E : 0xB4B4BC;
        const float card = light ? 0.55f : 0.07f;
        g_hits.clear();
        auto center = [&](const wchar_t* t, IDWriteTextFormat* font, D2D1_RECT_F r, UINT32 color) {
            font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            text(t, font, r, color);
            font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        };

        // sidebar
        brush->SetColor(D2D1::ColorF(light ? 0xFFFFFF : 0x000000, light ? 0.35f : 0.28f));
        g_dc->FillRectangle(D2D1::RectF(-2000, -2000, kSide, 2000), brush.Get());
        for (int i = 0; i < static_cast<int>(sizeof(kPageList) / sizeof(kPageList[0])); ++i) {
            const float y = 48 + i * 36.0f;
            const D2D1_RECT_F row = D2D1::RectF(10, y, kSide - 10, y + 32);
            if (i == g_page) fill(row, 9, light ? 0x000000 : 0xFFFFFF, 0.12f);
            const D2D1_RECT_F icon = D2D1::RectF(18, y + 5, 40, y + 27);
            fill(icon, 6, kPageList[i].color, 1);
            center(kPageList[i].glyph, g_icon.Get(), icon, 0xFFFFFF);
            text(kPageList[i].name, g_text.Get(), D2D1::RectF(50, y + 6, kSide - 12, y + 30), ink);
            g_hits.push_back({ row, [i] { g_page = i; } });
        }

        // isi halaman
        const float left = kSide + 20, right = kWidth - 20;
        text(kPageList[g_page].name, g_head.Get(), D2D1::RectF(left, 20, right, 56), ink);
        float y = 64;
        for (const Option& o : kOptions) {
            if (o.page != g_page) continue;
            int Settings::* member = o.value;
            const int value = g_settings.*member;
            if (o.kind == Kind::Style) {
                const wchar_t* names[] = { L"Classic", L"Floating" };
                const float width = (right - left - 12) / 2;
                for (int i = 0; i < 2; ++i) {
                    const float x = left + i * (width + 12);
                    const D2D1_RECT_F box = D2D1::RectF(x, y, x + width, y + 100);
                    fill(box, 12, 0xFFFFFF, card);
                    if (value == i) {
                        brush->SetColor(D2D1::ColorF(0x2F9BFF));
                        g_dc->DrawRoundedRectangle(D2D1::RoundedRect(box, 12, 12), brush.Get(), 2);
                    }
                    // gambar mini: layar dengan notch
                    fill(D2D1::RectF(x + 12, y + 10, x + width - 12, y + 66), 4, 0x8E9BE8, 1);
                    const float mid = x + width / 2, top = y + 10 + i * 6.0f;
                    fill(D2D1::RectF(mid - 34, top, mid + 34, top + 14), i ? 7.0f : 3.0f, 0x000000, 1);
                    center(names[i], g_text.Get(), D2D1::RectF(x, y + 70, x + width, y + 96), ink);
                    g_hits.push_back({ box, [member, i] { Set(member, i); } });
                }
                y += 110;
                continue;
            }
            const D2D1_RECT_F row = D2D1::RectF(left, y, right, y + 50);
            fill(row, 10, 0xFFFFFF, card);
            const bool hasNote = o.note[0] != L'\0';
            text(o.title, g_text.Get(), D2D1::RectF(left + 14, y + (hasNote ? 7.0f : 15.0f), right - 140, y + 46), ink);
            if (hasNote)
                text(o.note, g_note.Get(), D2D1::RectF(left + 14, y + 28, right - 140, y + 48), dim);
            const float cy = y + 25;
            if (o.kind == Kind::Toggle) {
                const float x = right - 56;
                const D2D1_RECT_F pill = D2D1::RectF(x, cy - 11, x + 42, cy + 11);
                fill(pill, 11, value ? 0x34C759 : (light ? 0x000000 : 0xFFFFFF), value ? 1.0f : 0.22f);
                brush->SetColor(D2D1::ColorF(0xFFFFFF));
                g_dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(value ? x + 31 : x + 11, cy), 9, 9), brush.Get());
                g_hits.push_back({ pill, [member, value] { Set(member, !value); } });
            } else if (o.kind == Kind::Segment) {
                const float x = right - 138;
                fill(D2D1::RectF(x, cy - 13, x + 126, cy + 13), 7, 0x000000, light ? 0.10f : 0.30f);
                for (int i = 0; i < 2; ++i) {
                    const D2D1_RECT_F part = D2D1::RectF(x + 2 + i * 61.0f, cy - 11, x + 63 + i * 61.0f, cy + 11);
                    if (value == i) fill(part, 6, light ? 0xFFFFFF : 0x6E6E78, 1);
                    center(i ? o.second : o.first, g_note.Get(), part, ink);
                    g_hits.push_back({ part, [member, i] { Set(member, i); } });
                }
            } else {
                const D2D1_RECT_F minus = D2D1::RectF(right - 120, cy - 11, right - 98, cy + 11);
                const D2D1_RECT_F plus = D2D1::RectF(right - 36, cy - 11, right - 14, cy + 11);
                fill(minus, 11, 0x808088, 0.35f);
                fill(plus, 11, 0x808088, 0.35f);
                center(L"-", g_text.Get(), minus, ink);
                center(L"+", g_text.Get(), plus, ink);
                center((std::to_wstring(value) + L"%").c_str(), g_text.Get(),
                    D2D1::RectF(right - 98, cy - 11, right - 36, cy + 11), ink);
                g_hits.push_back({ minus, [member, value] { Set(member, value > 40 ? value - 10 : 40); } });
                g_hits.push_back({ plus, [member, value] { Set(member, value < 100 ? value + 10 : 100); } });
            }
            y += 56;
        }
        const float dpi = DpiScale();
        g_dc->SetTransform(D2D1::Matrix3x2F::Scale(dpi, dpi));
        const UINT32 colors[3] = { 0xFF5F57, 0xFEBC2E, 0x28C840 };
        for (int i = 0; i < 3; ++i) {
            const D2D1_POINT_2F c = ButtonCenter(i);
            brush->SetColor(D2D1::ColorF(colors[i]));
            g_dc->FillEllipse(D2D1::Ellipse(c, 6.5f, 6.5f), brush.Get());
            if (!g_hoverButtons) continue;
            brush->SetColor(D2D1::ColorF(0x000000, 0.55f));
            auto line = [&](float x1, float y1, float x2, float y2) {
                g_dc->DrawLine(D2D1::Point2F(c.x + x1, c.y + y1), D2D1::Point2F(c.x + x2, c.y + y2),
                    brush.Get(), 1.3f);
            };
            if (i == 0) { line(-2.8f, -2.8f, 2.8f, 2.8f); line(-2.8f, 2.8f, 2.8f, -2.8f); }
            if (i == 1) line(-3.5f, 0, 3.5f, 0);
            if (i == 2) { line(-3.5f, 0, 3.5f, 0); line(0, -3.5f, 0, 3.5f); }
        }
        g_dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    if (FAILED(g_dc->EndDraw()) || FAILED(g_swap->Present(1, 0))) ReleaseGraphics();
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        Paint();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_NCHITTEST: {  // bagian atas bisa ditarik untuk memindahkan jendela
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        const float x = static_cast<float>(p.x), y = static_cast<float>(p.y);
        if (!IsZoomed(hwnd) && y < 40 * DpiScale() && ButtonAt(x, y) < 0) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        const float x = GET_X_LPARAM(lp) / DpiScale(), y = GET_Y_LPARAM(lp) / DpiScale();
        const bool hover = x < 78 && y < 36;
        if (hover != g_hoverButtons) {
            g_hoverButtons = hover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hoverButtons = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const float px = static_cast<float>(GET_X_LPARAM(lp)), py = static_cast<float>(GET_Y_LPARAM(lp));
        const int button = ButtonAt(px, py);
        if (button == 0) DestroyWindow(hwnd);
        if (button == 1) ShowWindow(hwnd, SW_MINIMIZE);
        if (button == 2) ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        if (button >= 0) return 0;

        float scale, ox, oy;
        Layout(scale, ox, oy);
        const float x = (px - ox) / scale, y = (py - oy) / scale;
        for (const Hit& hit : g_hits) {
            if (x < hit.area.left || x > hit.area.right || y < hit.area.top || y > hit.area.bottom) continue;
            const auto action = hit.action;
            action();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        return 0;
    }
    case WM_SIZE:
        ReleaseGraphics();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {  // maximize tidak menutupi taskbar
        MONITORINFO mi = { sizeof(mi) };
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            auto* info = reinterpret_cast<MINMAXINFO*>(lp);
            info->ptMaxPosition = { mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top };
            info->ptMaxSize = { mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top };
        }
        return 0;
    }
    case WM_DESTROY:  // lepas semua supaya hemat RAM saat ditutup
        ReleaseGraphics();
        g_head.Reset();
        g_text.Reset();
        g_note.Reset();
        g_icon.Reset();
        g_hits.clear();
        g_dwrite.Reset();
        g_hoverButtons = false;
        g_window = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

void SettingsLoad() {
    const std::wstring path = IniPath();
    for (const Option& o : kOptions)
        g_settings.*o.value = static_cast<int>(GetPrivateProfileIntW(L"set", o.key, g_settings.*o.value,
            path.c_str()));
    if (g_settings.opacity < 40 || g_settings.opacity > 100) g_settings.opacity = 100;
}

void SettingsOpen(HINSTANCE instance) {
    if (g_window) {
        ShowWindow(g_window, SW_RESTORE);
        SetForegroundWindow(g_window);
        return;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(g_dwrite.GetAddressOf())))) return;
    if (FAILED(g_dwrite->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12, L"en-US", &g_icon))) return;
    auto font = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
        return SUCCEEDED(g_dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"id-ID", &out));
    };
    if (!font(19, DWRITE_FONT_WEIGHT_BOLD, g_head) || !font(13, DWRITE_FONT_WEIGHT_SEMI_BOLD, g_text) ||
        !font(11, DWRITE_FONT_WEIGHT_NORMAL, g_note)) return;

    WNDCLASSW wc = {};
    wc.lpfnWndProc = Proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"AkashaSettings";
    RegisterClassW(&wc);

    const UINT dpi = GetDpiForSystem();
    const int w = MulDiv(static_cast<int>(kWidth), dpi, 96), h = MulDiv(static_cast<int>(kHeight), dpi, 96);
    g_window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, wc.lpszClassName, L"Akasha",
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
        nullptr, nullptr, instance, nullptr);
    if (!g_window) return;
    ApplyGlass();
    ShowWindow(g_window, SW_SHOW);
    SetForegroundWindow(g_window);
}