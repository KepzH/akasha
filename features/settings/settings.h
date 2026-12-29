// Pengaturan + jendela setting
#pragma once
#include <windows.h>

struct Settings {
    int light = 0;       // 0 gelap, 1 terang
    int floating = 0;    // 0 menempel di tepi, 1 melayang
    int opacity = 100;   // kepekatan notch, persen
    int click = 0;       // 0 buka saat disentuh, 1 saat diklik
    int fast = 0;        // kecepatan animasi
    int dots = 1;        // titik halaman
    int lyrics = 1;
    int idle = 1;
    int albumColor = 1;
    int shelf = 1;
    int battery = 1;
    int startup = 0;
};
extern Settings g_settings;

void SettingsLoad();
void SettingsOpen(HINSTANCE instance);