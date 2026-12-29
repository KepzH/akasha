// MyIsland - dynamic island: media player, alarm, animasi idle
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <dcomp.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cwchar>
#include <string>

#include "features/media/media.h"
#include "features/settings/settings.h"
#include "features/shelf/shelf.h"
#include <map>

#ifdef _MSC_VER
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#endif

using Microsoft::WRL::ComPtr;

namespace {

// Semua ukuran dalam satuan skala 100%
constexpr UINT kTrayMsg = WM_APP + 1;
UINT g_taskbarCreated = 0;
constexpr float kWinW = 560, kWinH = 170, kTop = 0;
constexpr float kEar = 11;  // lengkungan yang menyatu dengan tepi atas
constexpr int kPages = 3;   // 0 = media, 1 = rak file, 2 = alarm
constexpr float kToastW = 300;
constexpr float kIdleW = 130, kMusicW = 260, kCompactH = 34;
constexpr float kOpenW = 480, kOpenH = 140;
constexpr float kRingW = 340, kRingH = 90;

struct Spring {
    float value, speed = 0;
    void Step(float target, float dt) {
        speed += (260.0f * (target - value) - 26.0f * speed) * dt;
        value += speed * dt;
    }
    bool Settled(float target) const {
        return std::fabs(target - value) < 0.3f && std::fabs(speed) < 2.0f;
    }
};

struct Alarm {
    int hour = 7, minute = 0;
    bool on = false;
} g_alarm;

HWND g_hwnd;
float g_scale = 1.0f;
Spring g_width{ kIdleW }, g_height{ kCompactH };
MediaInfo g_media;
bool g_hover = false, g_ringing = false, g_running = true;
ULONGLONG g_leaveAt = 0, g_ringStart = 0;
int g_lastFired = -1;
int g_pageIndex = 0;
Spring g_page{ 0 }, g_scroll{ 0 };  // page: halaman x 100, scroll: nomor baris x 56
float g_dragX = 0;
bool g_dragging = false;
int g_hwheel = 0;
ULONGLONG g_toastUntil = 0;
int g_percent = 0, g_lastPower = -1;  // -1: status awal belum dibaca
bool g_charging = false, g_lowWarned = false;
int g_dragItem = -1;                  // item rak yang sedang ditekan
float g_dragY = 0;
std::map<std::wstring, ComPtr<ID2D1Bitmap>> g_icons;
ULONGLONG g_lastSwipe = 0;
std::shared_ptr<const std::vector<LyricLine>> g_scrollSource;
D2D1_COLOR_F g_accent = { 0.35f, 0.85f, 0.55f, 1.0f };

ComPtr<ID3D11Device> g_d3d;
ComPtr<IDXGISwapChain1> g_swapChain;
ComPtr<ID2D1Factory1> g_factory;
ComPtr<ID2D1DeviceContext> g_dc;
ComPtr<IDCompositionDevice> g_comp;
ComPtr<IDCompositionTarget> g_target;
ComPtr<IDCompositionVisual> g_visual;
ComPtr<IDWriteTextFormat> g_small, g_normal, g_big, g_lyric;
ComPtr<ID2D1SolidColorBrush> g_brush;
ComPtr<ID2D1Bitmap> g_art;
std::shared_ptr<const std::vector<uint8_t>> g_artSource;

// ---------- simpan alarm ----------
std::wstring AlarmPath() {
    wchar_t dir[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return std::wstring(dir) + L"\\MyIsland.ini";
}

void LoadAlarm() {
    const std::wstring path = AlarmPath();
    g_alarm.hour = GetPrivateProfileIntW(L"alarm", L"jam", 7, path.c_str()) % 24;
    g_alarm.minute = GetPrivateProfileIntW(L"alarm", L"menit", 0, path.c_str()) % 60;
    g_alarm.on = GetPrivateProfileIntW(L"alarm", L"aktif", 0, path.c_str()) != 0;
}

void SaveAlarm() {
    const std::wstring path = AlarmPath();
    WritePrivateProfileStringW(L"alarm", L"jam", std::to_wstring(g_alarm.hour).c_str(), path.c_str());
    WritePrivateProfileStringW(L"alarm", L"menit", std::to_wstring(g_alarm.minute).c_str(), path.c_str());
    WritePrivateProfileStringW(L"alarm", L"aktif", g_alarm.on ? L"1" : L"0", path.c_str());
}

void StopRinging() {
    g_ringing = false;
    PlaySoundW(nullptr, nullptr, 0);
}

void CheckAlarm() {
    if (g_ringing && GetTickCount64() - g_ringStart > 60000) StopRinging();
    SYSTEMTIME now;
    GetLocalTime(&now);
    const int minuteOfDay = now.wHour * 60 + now.wMinute;
    if (minuteOfDay != g_lastFired) g_lastFired = -1;
    if (!g_alarm.on || g_lastFired == minuteOfDay ||
        now.wHour != g_alarm.hour || now.wMinute != g_alarm.minute)
        return;
    g_lastFired = minuteOfDay;
    g_ringing = true;
    g_ringStart = GetTickCount64();
    if (!PlaySoundW(L"C:\\Windows\\Media\\Alarm01.wav", nullptr,
            SND_FILENAME | SND_ASYNC | SND_LOOP | SND_NODEFAULT))
        PlaySoundW(L"SystemExclamation", nullptr, SND_ALIAS | SND_ASYNC | SND_LOOP);
}

// ---------- grafis ----------
void ReleaseGraphics() {
    g_brush.Reset();
    g_art.Reset();
    g_artSource.reset();
    g_icons.clear();
    g_small.Reset();
    g_normal.Reset();
    g_big.Reset();
    g_lyric.Reset();
    g_visual.Reset();
    g_target.Reset();
    g_comp.Reset();
    g_dc.Reset();
    g_factory.Reset();
    g_swapChain.Reset();
    g_d3d.Reset();
}

bool CreateGraphics() {
    ReleaseGraphics();
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr);
    if (FAILED(hr)) return false;

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> dxgiFactory;
    if (FAILED(g_d3d.As(&dxgiDevice))) return false;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(kWinW * g_scale);
    desc.Height = static_cast<UINT>(kWinH * g_scale);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(dxgiFactory->CreateSwapChainForComposition(g_d3d.Get(), &desc, nullptr, &g_swapChain)))
        return false;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_factory.GetAddressOf())))
        return false;
    ComPtr<ID2D1Device> d2dDevice;
    if (FAILED(g_factory->CreateDevice(dxgiDevice.Get(), &d2dDevice))) return false;
    if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g_dc))) return false;

    ComPtr<IDXGISurface> surface;
    if (FAILED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    D2D1_BITMAP_PROPERTIES1 props = {};
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    props.dpiX = props.dpiY = 96.0f * g_scale;
    props.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(g_dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bitmap))) return false;
    g_dc->SetTarget(bitmap.Get());
    g_dc->SetDpi(96.0f * g_scale, 96.0f * g_scale);
    g_dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(g_dc->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &g_brush))) return false;

    ComPtr<IDWriteFactory> dwrite;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))))
        return false;
    auto makeFont = [&](float size, ComPtr<IDWriteTextFormat>& out) {
        if (FAILED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"id-ID", &out)))
            return false;
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trimming = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> dots;
        if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(out.Get(), &dots)))
            out->SetTrimming(&trimming, dots.Get());
        return true;
    };
    if (!makeFont(11.0f, g_small) || !makeFont(13.0f, g_normal) || !makeFont(24.0f, g_big) ||
        !makeFont(14.0f, g_lyric)) return false;
    g_lyric->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&g_comp)))) return false;
    if (FAILED(g_comp->CreateTargetForHwnd(g_hwnd, TRUE, &g_target))) return false;
    if (FAILED(g_comp->CreateVisual(&g_visual))) return false;
    g_visual->SetContent(g_swapChain.Get());
    g_target->SetRoot(g_visual.Get());
    return SUCCEEDED(g_comp->Commit());
}

// ---------- tata letak tombol (tampilan terbuka) ----------
D2D1_RECT_F Box(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }
bool Inside(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}
constexpr float kMid = kWinW / 2;
const D2D1_RECT_F kPrevBtn = Box(kMid - 80, 80, 40, 32);
const D2D1_RECT_F kPlayBtn = Box(kMid - 20, 80, 40, 32);
const D2D1_RECT_F kNextBtn = Box(kMid + 40, 80, 40, 32);
const D2D1_RECT_F kHourBox = Box(kMid - 74, 46, 60, 48);
const D2D1_RECT_F kMinBox = Box(kMid + 6, 46, 60, 48);
const D2D1_RECT_F kToggleBtn = Box(kMid + 96, 56, 64, 28);
const D2D1_RECT_F kStopBtn = Box(kMid + 60, kTop + 28, 80, 34);
const D2D1_RECT_F kLeftArrow = Box(kMid - kOpenW / 2 + 4, 46, 28, 44);
const D2D1_RECT_F kRightArrow = Box(kMid + kOpenW / 2 - 32, 46, 28, 44);

// ---------- menggambar ----------
void Color(float r, float g, float b, float a) { g_brush->SetColor(D2D1::ColorF(r, g, b, a)); }

float Lift() { return g_settings.floating ? 8.0f : 0.0f; }

void Ink(float a) {
    const float v = g_settings.light ? 0.08f : 1.0f;
    Color(v, v, v, a);
}

void Text(const std::wstring& s, IDWriteTextFormat* font, D2D1_RECT_F area,
          DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_CENTER) {
    font->SetTextAlignment(align);
    g_dc->DrawText(s.c_str(), static_cast<UINT32>(s.size()), font, area, g_brush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Round(D2D1_RECT_F r, float radius) {
    g_dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g_brush.Get());
}

void Triangle(float x, float y, float size, float direction) {  // direction: 1 kanan, -1 kiri
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(g_factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(x - size * 0.45f * direction, y - size * 0.55f),
        D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(x + size * 0.55f * direction, y));
    sink->AddLine(D2D1::Point2F(x - size * 0.45f * direction, y + size * 0.55f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    g_dc->FillGeometry(path.Get(), g_brush.Get());
}

void Accent(float alpha) {
    D2D1_COLOR_F c = g_settings.albumColor ? g_accent : D2D1::ColorF(0.35f, 0.85f, 0.55f);
    const float k = g_settings.light ? 0.55f : 1.0f;  // digelapkan supaya terbaca di tema terang
    Color(c.r * k, c.g * k, c.b * k, alpha);
}

void Equalizer(float x, float centerY, float t, bool moving) {
    Accent(1);
    for (int i = 0; i < 4; ++i) {
        const float h = moving ? 5 + 11 * std::fabs(std::sin(t * (3.1f + i * 0.9f) + i)) : 4;
        Round(Box(x + i * 5.0f, centerY - h / 2, 3, h), 1.5f);
    }
}

// Animasi idle: dua mata yang berkedip dan sesekali melirik
void IdleFace(float centerY, float t) {
    const float blink = std::fmod(t, 4.0f) < 0.15f ? 0.15f : 1.0f;
    const float look = std::sin(t * 0.7f) * std::sin(t * 0.23f) * 14.0f;
    Ink(0.9f);
    for (float side : { -9.0f, 9.0f }) {
        g_dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kMid + side + look, centerY),
            3.5f, 4.5f * blink), g_brush.Get());
    }
}

std::wstring TwoDigits(int n) {
    wchar_t buffer[8];
    swprintf(buffer, 8, L"%02d", n);
    return buffer;
}

// ---------- foto album dan lirik ----------
void UpdateArt() {
    if (g_artSource == g_media.art) return;
    g_artSource = g_media.art;
    g_art.Reset();
    g_accent = D2D1::ColorF(0.35f, 0.85f, 0.55f);
    if (!g_artSource || !g_dc) return;

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wic)))) return;
    if (FAILED(wic->CreateStream(&stream))) return;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(g_artSource->data()),
            static_cast<DWORD>(g_artSource->size())))) return;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr,
            WICDecodeMetadataCacheOnDemand, &decoder))) return;
    if (FAILED(decoder->GetFrame(0, &frame))) return;

    // potong tengah jadi persegi, lalu kecilkan supaya hemat memori
    UINT width = 0, height = 0;
    frame->GetSize(&width, &height);
    const UINT side = width < height ? width : height;
    if (side == 0) return;
    ComPtr<IWICBitmapClipper> clipper;
    const WICRect crop = { static_cast<INT>((width - side) / 2), static_cast<INT>((height - side) / 2),
        static_cast<INT>(side), static_cast<INT>(side) };
    if (FAILED(wic->CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(frame.Get(), &crop)))
        return;
    const UINT target = static_cast<UINT>(56 * g_scale);
    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(clipper.Get(), target, target, WICBitmapInterpolationModeFant)))
        return;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return;
    static_cast<ID2D1RenderTarget*>(g_dc.Get())->CreateBitmapFromWicBitmap(
        converter.Get(), nullptr, &g_art);

    // rata-rata warna, pixel yang berwarna diberi bobot lebih, lalu diterangkan
    std::vector<BYTE> pixels(static_cast<size_t>(target) * target * 4);
    if (FAILED(converter->CopyPixels(nullptr, target * 4, static_cast<UINT>(pixels.size()),
            pixels.data()))) return;
    double r = 0, g = 0, b = 0, total = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        const int pb = pixels[i], pg = pixels[i + 1], pr = pixels[i + 2];
        const int high = pr > pg ? (pr > pb ? pr : pb) : (pg > pb ? pg : pb);
        const int low = pr < pg ? (pr < pb ? pr : pb) : (pg < pb ? pg : pb);
        const double weight = 1 + (high - low);
        r += pr * weight; g += pg * weight; b += pb * weight; total += weight;
    }
    if (total <= 0) return;
    r /= total; g /= total; b /= total;
    const double high = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (high < 1) return;
    const double boost = 235.0 / high;
    auto mix = [&](double v) { return static_cast<float>((v * boost * 0.8 + 255 * 0.2) / 255); };
    g_accent = D2D1::ColorF(mix(r), mix(g), mix(b));
}

// Gambar album bersudut bulat; kotak abu-abu kalau tidak ada gambar
void DrawArt(D2D1_RECT_F r, float radius, float alpha) {
    ComPtr<ID2D1BitmapBrush> brush;
    if (!g_art || FAILED(static_cast<ID2D1RenderTarget*>(g_dc.Get())->CreateBitmapBrush(g_art.Get(), &brush))) {
        Ink(alpha * 0.12f);
        Round(r, radius);
        return;
    }
    const D2D1_SIZE_F size = g_art->GetSize();
    brush->SetTransform(D2D1::Matrix3x2F::Scale((r.right - r.left) / size.width,
        (r.bottom - r.top) / size.height) * D2D1::Matrix3x2F::Translation(r.left, r.top));
    brush->SetOpacity(alpha);
    g_dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush.Get());
}

int LyricIndex() {
    if (!g_media.lyrics) return 0;
    double position = g_media.position;
    if (g_media.playing) position += (GetTickCount64() - g_media.sampledAt) / 1000.0;
    int index = 0;
    for (size_t i = 0; i < g_media.lyrics->size(); ++i) {
        if ((*g_media.lyrics)[i].time > position + 0.2) break;
        index = static_cast<int>(i);
    }
    return index;
}

// Baris lirik yang sedang dinyanyikan, bergeser halus saat ganti baris
void DrawLyric(D2D1_RECT_F area, float alpha) {
    if (!g_settings.lyrics) return;
    if (!g_media.lyrics || g_media.lyrics->empty()) {
        Ink(alpha * 0.3f);
        Text(g_media.available ? L"Lirik tidak ditemukan" : L"", g_small.Get(), area);
        return;
    }
    const float centerY = (area.top + area.bottom) / 2;
    g_dc->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (int i = 0; i < static_cast<int>(g_media.lyrics->size()); ++i) {
        const float y = centerY + i * 56.0f - g_scroll.value;
        if (y < area.top - 56 || y > area.bottom + 56) continue;
        Accent(alpha);
        const std::wstring& line = (*g_media.lyrics)[i].text;
        Text(line.empty() ? L"\x266A" : line, g_lyric.Get(),
            D2D1::RectF(area.left, y - 28, area.right, y + 28), DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    g_dc->PopAxisAlignedClip();
}

void DrawCompact(float left, float right, float t, float alpha) {
    const float cy = kTop + kCompactH / 2;
    if (g_media.available && g_media.playing) {
        DrawArt(Box(left + 6, cy - 12, 24, 24), 7, alpha);
        Equalizer(right - 30, cy, t, true);
        const std::wstring label = g_media.title.empty() ? L"Sedang memutar" : g_media.title;
        Ink(alpha);
        Text(label, g_normal.Get(),
            D2D1::RectF(left + 38, kTop, right - 38, kTop + kCompactH));
    } else if (g_settings.idle) {
        IdleFace(cy, t);
    } else {
        SYSTEMTIME time;
        GetLocalTime(&time);
        Ink(alpha);
        Text(TwoDigits(time.wHour) + L"." + TwoDigits(time.wMinute), g_normal.Get(),
            D2D1::RectF(left, kTop, right, kTop + kCompactH));
    }
}

void DrawMediaPage(float alpha) {
    DrawArt(Box(kMid - 204, 14, 56, 56), 12, alpha);
    Ink(alpha);
    const std::wstring title = !g_media.available ? L"Tidak ada media" : g_media.title;
    Text(title, g_normal.Get(), D2D1::RectF(kMid - 136, 20, kMid - 6, 42),
        DWRITE_TEXT_ALIGNMENT_LEADING);
    Ink(alpha * 0.55f);
    Text(g_media.artist, g_small.Get(), D2D1::RectF(kMid - 136, 42, kMid - 6, 62),
        DWRITE_TEXT_ALIGNMENT_LEADING);
    DrawLyric(D2D1::RectF(kMid + 10, 14, kMid + 204, 70), alpha);

    Ink(alpha * (g_media.available ? 1.0f : 0.3f));
    const float cy = kPrevBtn.top + 16;
    Triangle(kPrevBtn.left + 16, cy, 11, -1);
    Triangle(kPrevBtn.left + 26, cy, 11, -1);
    Triangle(kNextBtn.left + 14, cy, 11, 1);
    Triangle(kNextBtn.left + 24, cy, 11, 1);
    if (g_media.playing) {
        Round(Box(kMid - 7, cy - 8, 5, 16), 1.5f);
        Round(Box(kMid + 2, cy - 8, 5, 16), 1.5f);
    } else {
        Triangle(kMid, cy, 18, 1);
    }
}

D2D1_RECT_F ShelfItem(size_t i) { return Box(kMid - 192 + i * 78.0f, 36, 72, 80); }
D2D1_RECT_F ShelfRemove(size_t i) { return Box(ShelfItem(i).right - 20, ShelfItem(i).top, 20, 20); }
const D2D1_RECT_F kClearBtn = Box(kMid + 110, 8, 80, 22);

// Ikon file dari Windows, disimpan supaya tidak dibuat ulang tiap frame
ID2D1Bitmap* FileIcon(const std::wstring& path) {
    auto found = g_icons.find(path);
    if (found != g_icons.end()) return found->second.Get();
    ComPtr<ID2D1Bitmap>& slot = g_icons[path];
    SHFILEINFOW info = {};
    if (!SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON))
        return nullptr;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> source;
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateBitmapFromHICON(info.hIcon, &source)) &&
        SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        static_cast<ID2D1RenderTarget*>(g_dc.Get())->CreateBitmapFromWicBitmap(
            converter.Get(), nullptr, &slot);
    DestroyIcon(info.hIcon);
    return slot.Get();
}

void DrawShelfPage(float alpha) {
    Ink(alpha * 0.55f);
    Text(L"Rak file", g_small.Get(), Box(kMid - 192, 8, 120, 22), DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!g_settings.shelf || g_shelf.empty()) {
        Text(g_settings.shelf ? L"Seret file ke sini" : L"Rak file dimatikan", g_normal.Get(),
            Box(kMid - 190, 44, 380, 60));
        return;
    }
    Text(L"Kosongkan", g_small.Get(), kClearBtn, DWRITE_TEXT_ALIGNMENT_TRAILING);
    for (size_t i = 0; i < g_shelf.size(); ++i) {
        const D2D1_RECT_F r = ShelfItem(i);
        Ink(alpha * 0.10f);
        Round(r, 12);
        if (ID2D1Bitmap* icon = FileIcon(g_shelf[i]))
            g_dc->DrawBitmap(icon, Box(r.left + 20, r.top + 14, 32, 32), alpha);
        const size_t slash = g_shelf[i].find_last_of(L"\\/");
        Ink(alpha);
        Text(slash == std::wstring::npos ? g_shelf[i] : g_shelf[i].substr(slash + 1), g_small.Get(),
            D2D1::RectF(r.left + 4, r.top + 52, r.right - 4, r.top + 74));
        Ink(alpha * 0.6f);
        Text(L"\x00D7", g_normal.Get(), ShelfRemove(i));
    }
}

// Muncul sebentar saat charger dipasang/dicabut atau baterai lemah
void DrawToast(float left, float right) {
    const float cy = kTop + kCompactH / 2;
    const bool low = !g_charging && g_percent <= 20;
    Ink(1);
    Text(g_charging ? L"Mengisi daya" : (low ? L"Baterai lemah" : L"Charger dicabut"), g_normal.Get(),
        D2D1::RectF(left + 16, kTop, right - 90, kTop + kCompactH), DWRITE_TEXT_ALIGNMENT_LEADING);
    Text(std::to_wstring(g_percent) + L"%", g_normal.Get(),
        D2D1::RectF(right - 100, kTop, right - 46, kTop + kCompactH), DWRITE_TEXT_ALIGNMENT_TRAILING);
    Ink(0.4f);
    g_dc->DrawRoundedRectangle(D2D1::RoundedRect(Box(right - 40, cy - 6, 22, 12), 3, 3),
        g_brush.Get(), 1);
    Round(Box(right - 17, cy - 3, 2, 6), 1);
    if (low) Color(1.0f, 0.35f, 0.3f, 1);
    else Color(0.2f, 0.78f, 0.35f, 1);
    Round(Box(right - 38, cy - 4, 18 * g_percent / 100.0f, 8), 1.5f);
}

void CheckPower() {
    SYSTEM_POWER_STATUS power = {};
    if (!GetSystemPowerStatus(&power) || (power.BatteryFlag & 128) || power.BatteryLifePercent > 100 ||
        power.ACLineStatus > 1) return;  // tidak ada baterai
    g_percent = power.BatteryLifePercent;
    g_charging = power.ACLineStatus == 1;
    bool show = g_lastPower >= 0 && g_lastPower != power.ACLineStatus;
    g_lastPower = power.ACLineStatus;
    if (g_charging || g_percent > 20) g_lowWarned = false;
    else if (!g_lowWarned) { g_lowWarned = true; show = true; }
    if (show && g_settings.battery) g_toastUntil = GetTickCount64() + 3500;
}

void DrawAlarmPage(float alpha) {
    Ink(alpha * 0.55f);
    Text(L"Alarm", g_normal.Get(), Box(kMid - 180, 46, 80, 48), DWRITE_TEXT_ALIGNMENT_LEADING);
    Text(L"klik atau scroll angka untuk mengatur", g_small.Get(), Box(kMid - 160, 100, 320, 20));
    Ink(alpha * 0.12f);
    Round(kHourBox, 12);
    Round(kMinBox, 12);
    Ink(alpha);
    Text(TwoDigits(g_alarm.hour), g_big.Get(), kHourBox);
    Text(L":", g_big.Get(), Box(kHourBox.right, kHourBox.top, 20, 46));
    Text(TwoDigits(g_alarm.minute), g_big.Get(), kMinBox);
    if (g_alarm.on) Accent(alpha);
    else Ink(alpha * 0.18f);
    Round(kToggleBtn, 14);
    if (g_alarm.on) {
        const float v = g_settings.light ? 1.0f : 0.0f;
        Color(v, v, v, alpha);
    } else {
        Ink(alpha);
    }
    Text(g_alarm.on ? L"Aktif" : L"Mati", g_normal.Get(), kToggleBtn);
}

void Arrow(const D2D1_RECT_F& r, float direction, float alpha) {
    const float x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    Ink(alpha * 0.55f);
    g_dc->DrawLine(D2D1::Point2F(x - 3 * direction, y - 7), D2D1::Point2F(x + 3 * direction, y), g_brush.Get(), 2);
    g_dc->DrawLine(D2D1::Point2F(x + 3 * direction, y), D2D1::Point2F(x - 3 * direction, y + 7), g_brush.Get(), 2);
}

void DrawOpen(float alpha) {
    const float position = g_page.value / 100.0f;
    for (int page = 0; page < kPages; ++page) {
        const float offset = (page - position) * kOpenW;
        if (std::fabs(offset) >= kOpenW) continue;
        g_dc->SetTransform(D2D1::Matrix3x2F::Translation(offset, Lift()));
        if (page == 0) DrawMediaPage(alpha);
        else if (page == 1) DrawShelfPage(alpha);
        else DrawAlarmPage(alpha);
    }
    g_dc->SetTransform(D2D1::Matrix3x2F::Translation(0, Lift()));

    if (g_pageIndex > 0) Arrow(kLeftArrow, -1, alpha);
    if (g_pageIndex < kPages - 1) Arrow(kRightArrow, 1, alpha);
    for (int page = 0; g_settings.dots && page < kPages; ++page) {  // titik penanda halaman
        Ink(alpha * (page == g_pageIndex ? 0.9f : 0.25f));
        g_dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kMid - 5 + page * 10.0f, 128), 2.5f, 2.5f),
            g_brush.Get());
    }
}

void DrawRinging(float left, float t) {
    Color(1.0f, 0.65f, 0.2f, 0.6f + 0.4f * std::sin(t * 8));
    g_dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(left + 42, kTop + 45),
        11 + 3 * std::sin(t * 8), 11 + 3 * std::sin(t * 8)), g_brush.Get());
    Ink(1);
    Text(TwoDigits(g_alarm.hour) + L":" + TwoDigits(g_alarm.minute), g_big.Get(),
        Box(left + 70, kTop + 25, 90, 40));
    Color(1.0f, 0.35f, 0.3f, 1);
    Round(kStopBtn, 17);
    Color(1, 1, 1, 1);
    Text(L"Stop", g_normal.Get(), kStopBtn);
}

// Atas rata dengan tepi layar, samping melengkung ke dalam, bawah membulat
void DrawNotch(float left, float right, float height, float radius) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(g_factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
    auto pt = [](float x, float y) { return D2D1::Point2F(x, y); };
    const float k = radius * 0.45f;
    sink->BeginFigure(pt(left - kEar, 0), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(pt(left - kEar * 0.45f, 0), pt(left, kEar * 0.45f), pt(left, kEar)));
    sink->AddLine(pt(left, height - radius));
    sink->AddBezier(D2D1::BezierSegment(pt(left, height - k), pt(left + k, height), pt(left + radius, height)));
    sink->AddLine(pt(right - radius, height));
    sink->AddBezier(D2D1::BezierSegment(pt(right - k, height), pt(right, height - k), pt(right, height - radius)));
    sink->AddLine(pt(right, kEar));
    sink->AddBezier(D2D1::BezierSegment(pt(right, kEar * 0.45f), pt(right + kEar * 0.45f, 0), pt(right + kEar, 0)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return;
    g_dc->FillGeometry(path.Get(), g_brush.Get());
}

void Render() {
    if (!g_dc && !CreateGraphics()) {
        ReleaseGraphics();
        return;
    }
    const float t = static_cast<float>(GetTickCount64() % 600000) / 1000.0f;
    const float w = g_width.value, h = g_height.value;
    const float left = kMid - w / 2, right = kMid + w / 2;
    const float radius = h < 60 ? (g_settings.floating ? h / 2 : 14.0f) : 28.0f;
    const D2D1_RECT_F pill = D2D1::RectF(left, kTop, right, kTop + h);

    UpdateArt();
    g_dc->BeginDraw();
    g_dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    g_dc->SetTransform(D2D1::Matrix3x2F::Translation(0, Lift()));
    const float solid = g_settings.opacity / 100.0f;
    if (g_settings.light) Color(0.96f, 0.96f, 0.97f, solid);
    else Color(0, 0, 0, solid);
    if (g_settings.floating) Round(pill, radius);
    else DrawNotch(left, right, kTop + h, radius);
    g_dc->PushAxisAlignedClip(pill, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (g_ringing) {
        DrawRinging(left, t);
    } else {
        // isi baru muncul setelah pil cukup besar
        float open = (h - 80) / (kOpenH - 80);
        open = open < 0 ? 0 : (open > 1 ? 1 : open);
        if (open > 0) DrawOpen(open);
        else if (h < 60) {
            if (GetTickCount64() < g_toastUntil) DrawToast(left, right);
            else DrawCompact(left, right, t, 1);
        }
    }
    g_dc->PopAxisAlignedClip();
    if (FAILED(g_dc->EndDraw()) || FAILED(g_swapChain->Present(1, 0))) ReleaseGraphics();

    // Area di luar notch tidak menangkap klik
    auto px = [](float v) { return static_cast<int>(std::lround(v * g_scale)); };
    static RECT last = {};
    const RECT notch = { px(left) - 1, px(Lift()), px(right) + 2, px(kTop + h + Lift()) + 2 };
    if (!EqualRect(&last, &notch)) {
        last = notch;
        const int corner = px(radius * 2);
        HRGN region = CreateRoundRectRgn(notch.left, g_settings.floating ? notch.top - 1 : -corner,
            notch.right, notch.bottom, corner, corner);
        if (!g_settings.floating) {
            HRGN ears = CreateRectRgn(px(left - kEar) - 1, 0, px(right + kEar) + 2, px(kEar) + 1);
            CombineRgn(region, region, ears, RGN_OR);
            DeleteObject(ears);
        }
        SetWindowRgn(g_hwnd, region, FALSE);
    }
}

// ---------- input ----------
bool IsOpen() { return !g_ringing && g_height.value > kOpenH - 30; }

void GoToPage(int page) {
    g_pageIndex = page < 0 ? 0 : (page >= kPages ? kPages - 1 : page);
}

void OnClick(float x, float y) {
    if (!g_ringing && !g_hover) {  // mode "buka dengan klik"
        g_hover = true;
        return;
    }
    if (g_ringing) {
        if (Inside(kStopBtn, x, y)) StopRinging();
        return;
    }
    if (!IsOpen()) return;
    if (g_pageIndex > 0 && Inside(kLeftArrow, x, y)) { GoToPage(g_pageIndex - 1); return; }
    if (g_pageIndex < kPages - 1 && Inside(kRightArrow, x, y)) { GoToPage(g_pageIndex + 1); return; }
    if (g_pageIndex == 0) {
        if (Inside(kPrevBtn, x, y)) MediaSend(MediaCommand::Previous);
        if (Inside(kPlayBtn, x, y)) MediaSend(MediaCommand::Toggle);
        if (Inside(kNextBtn, x, y)) MediaSend(MediaCommand::Next);
    } else if (g_pageIndex == 1) {
        if (!g_settings.shelf) return;
        if (Inside(kClearBtn, x, y)) { g_shelf.clear(); g_icons.clear(); return; }
        for (size_t i = 0; i < g_shelf.size(); ++i)
            if (Inside(ShelfRemove(i), x, y)) { g_shelf.erase(g_shelf.begin() + i); return; }
    } else {
        if (Inside(kHourBox, x, y)) { g_alarm.hour = (g_alarm.hour + 1) % 24; SaveAlarm(); }
        if (Inside(kMinBox, x, y)) { g_alarm.minute = (g_alarm.minute + 1) % 60; SaveAlarm(); }
        if (Inside(kToggleBtn, x, y)) { g_alarm.on = !g_alarm.on; g_lastFired = -1; SaveAlarm(); }
    }
}

void OnWheel(float x, float y, int direction) {
    if (!IsOpen() || g_pageIndex != 2) return;
    if (Inside(kHourBox, x, y)) { g_alarm.hour = (g_alarm.hour + direction + 24) % 24; SaveAlarm(); }
    if (Inside(kMinBox, x, y)) { g_alarm.minute = (g_alarm.minute + direction + 60) % 60; SaveAlarm(); }
}

void TrayIcon(DWORD action) {
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = g_hwnd;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = kTrayMsg;
    data.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcscpy_s(data.szTip, L"MyIsland - klik untuk pengaturan");
    Shell_NotifyIconW(action, &data);
}

void TrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"Pengaturan");
    AppendMenuW(menu, MF_STRING, 2, L"Keluar");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_hwnd);
    const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, g_hwnd, nullptr);
    DestroyMenu(menu);
    if (choice == 1) SettingsOpen(GetModuleHandleW(nullptr));
    if (choice == 2) DestroyWindow(g_hwnd);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_taskbarCreated && msg == g_taskbarCreated) {  // explorer restart
        TrayIcon(NIM_ADD);
        return 0;
    }
    switch (msg) {
    case kTrayMsg:
        if (lp == WM_LBUTTONUP) SettingsOpen(GetModuleHandleW(nullptr));
        if (lp == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // jangan mencuri fokus dari aplikasi lain
    case WM_MOUSEMOVE: {
        if (g_dragging && g_dragItem >= 0 && (wp & MK_LBUTTON) &&
            (std::fabs(GET_X_LPARAM(lp) / g_scale - g_dragX) > 5 ||
             std::fabs((GET_Y_LPARAM(lp) / g_scale - Lift()) - g_dragY) > 5)) {
            const std::wstring path = g_shelf[g_dragItem];
            g_dragging = false;
            g_dragItem = -1;
            ReleaseCapture();
            ShelfDragOut(hwnd, path);
            return 0;
        }
        if (!g_settings.click) g_hover = true;
        g_leaveAt = 0;
        TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_leaveAt = GetTickCount64() + 300;
        return 0;
    case WM_LBUTTONDOWN:
        g_dragging = true;
        g_dragX = GET_X_LPARAM(lp) / g_scale;
        g_dragY = (GET_Y_LPARAM(lp) / g_scale - Lift());
        g_dragItem = -1;
        if (IsOpen() && g_pageIndex == 1 && g_settings.shelf)
            for (size_t i = 0; i < g_shelf.size(); ++i)
                if (Inside(ShelfItem(i), g_dragX, g_dragY) && !Inside(ShelfRemove(i), g_dragX, g_dragY))
                    g_dragItem = static_cast<int>(i);
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP: {
        if (!g_dragging) return 0;
        g_dragging = false;
        ReleaseCapture();
        const float x = GET_X_LPARAM(lp) / g_scale;
        if (IsOpen() && g_dragItem < 0 && std::fabs(x - g_dragX) > 50)  // geser dengan mouse
            GoToPage(g_pageIndex + (x < g_dragX ? 1 : -1));
        else
            OnClick(x, (GET_Y_LPARAM(lp) / g_scale - Lift()));
        return 0;
    }
    case WM_MOUSEHWHEEL: {  // geser dua jari di touchpad
        const ULONGLONG time = GetTickCount64();
        if (!IsOpen() || time - g_lastSwipe < 450) return 0;
        g_hwheel += GET_WHEEL_DELTA_WPARAM(wp);
        if (std::abs(g_hwheel) >= 120) {
            GoToPage(g_pageIndex + (g_hwheel > 0 ? 1 : -1));
            g_hwheel = 0;
            g_lastSwipe = time;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        OnWheel(p.x / g_scale, p.y / g_scale - Lift(), GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1);
        return 0;
    }
    case WM_RBUTTONUP:
        TrayMenu();
        return 0;
    case WM_DESTROY:
        TrayIcon(NIM_DELETE);
        ShelfUnregister(hwnd);
        StopRinging();
        ReleaseGraphics();
        g_running = false;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

namespace {
void OnFileDrag(bool over) {
    if (over) {
        g_hover = true;
        g_leaveAt = 0;
        g_pageIndex = 1;
    } else {
        g_leaveAt = GetTickCount64() + 1500;
    }
}
bool ShelfEnabled() { return g_settings.shelf; }
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CreateMutexW(nullptr, TRUE, L"MyIslandSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"MyIslandWindow";
    RegisterClassW(&wc);

    g_scale = GetDpiForSystem() / 96.0f;
    const int width = static_cast<int>(kWinW * g_scale);
    const int height = static_cast<int>(kWinH * g_scale);
    g_hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"MyIsland", WS_POPUP,
        (GetSystemMetrics(SM_CXSCREEN) - width) / 2, 0, width, height,
        nullptr, nullptr, instance, nullptr);
    if (!g_hwnd) return 1;

    OleInitialize(nullptr);
    LoadAlarm();
    SettingsLoad();
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    TrayIcon(NIM_ADD);
    ShelfRegister(g_hwnd, OnFileDrag, ShelfEnabled);
    MediaStart();
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);

    ULONGLONG previous = GetTickCount64(), nextCheck = 0;
    MSG msg;
    while (g_running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_running) break;

        const ULONGLONG now = GetTickCount64();
        if (now >= nextCheck) {
            nextCheck = now + 250;
            g_media = MediaGet();
            CheckAlarm();
            CheckPower();
        }
        if (g_leaveAt && now >= g_leaveAt) {
            g_hover = false;
            g_leaveAt = 0;
        }

        const bool music = g_media.available && g_media.playing;
        const float targetW = g_ringing ? kRingW : g_hover ? kOpenW : now < g_toastUntil ? kToastW : music ? kMusicW : kIdleW;
        const float targetH = g_ringing ? kRingH : g_hover ? kOpenH : kCompactH;

        const float pageTarget = g_pageIndex * 100.0f;
        const float scrollTarget = LyricIndex() * 56.0f;
        if (g_scrollSource != g_media.lyrics) {  // lagu baru: langsung ke posisinya
            g_scrollSource = g_media.lyrics;
            g_scroll = Spring{ scrollTarget };
        }
        float dt = (now - previous) / 1000.0f;
        previous = now;
        if (dt > 0.05f) dt = 0.05f;
        if (g_settings.fast) dt *= 1.6f;
        for (int i = 0; i < 4; ++i) {  // langkah kecil supaya pegasnya stabil
            g_width.Step(targetW, dt / 4);
            g_height.Step(targetH, dt / 4);
            g_page.Step(pageTarget, dt / 4);
            g_scroll.Step(scrollTarget, dt / 4);
        }
        const bool moving = !g_width.Settled(targetW) || !g_height.Settled(targetH) ||
            !g_page.Settled(pageTarget) || !g_scroll.Settled(scrollTarget);
        Render();

        // bergerak: ikut vsync. diam: sekitar 30 fps supaya hemat CPU
        MsgWaitForMultipleObjects(0, nullptr, FALSE, moving ? 5 : 33, QS_ALLINPUT);
    }

    MediaStop();
    OleUninitialize();
    return 0;
}