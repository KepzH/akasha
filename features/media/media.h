// Info dan kontrol media dari Windows (Spotify, browser, dll)
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct LyricLine {
    double time;  // detik
    std::wstring text;
};

struct MediaInfo {
    bool available = false;
    bool playing = false;
    std::wstring title;
    std::wstring artist;
    double position = 0;                  // detik, pada saat sampledAt
    unsigned long long sampledAt = 0;     // GetTickCount64
    std::shared_ptr<const std::vector<uint8_t>> art;     // file gambar mentah
    std::shared_ptr<const std::vector<LyricLine>> lyrics;
};

enum class MediaCommand { Toggle, Next, Previous };

void MediaStart();
void MediaStop();
MediaInfo MediaGet();
void MediaSend(MediaCommand command);