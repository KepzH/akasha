// Berjalan di thread sendiri supaya animasi tidak ikut tersendat
#include "media.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/Windows.Web.Http.Headers.h>

#include <windows.h>
#undef GetObject  // bentrok dengan JsonValue::GetObject

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Data::Json;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Storage::Streams;
using namespace winrt::Windows::Web::Http;

namespace {

std::mutex g_lock;
std::condition_variable g_wake;
std::deque<MediaCommand> g_commands;
MediaInfo g_info;
bool g_quit = false;
std::thread g_thread;
std::wstring g_lyricsKey;   // lagu pemilik g_lyrics
std::shared_ptr<const std::vector<LyricLine>> g_lyrics;

// Format LRC: "[01:23.45] teks"
std::vector<LyricLine> ParseLrc(const std::wstring& text) {
    std::vector<LyricLine> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring row = text.substr(start, end - start);
        start = end + 1;

        int minute = 0;
        double second = 0;
        const size_t close = row.find(L']');
        if (close == std::wstring::npos || swscanf_s(row.c_str(), L"[%d:%lf]", &minute, &second) != 2)
            continue;
        std::wstring words = row.substr(close + 1);
        while (!words.empty() && iswspace(words.front())) words.erase(0, 1);
        while (!words.empty() && iswspace(words.back())) words.pop_back();
        lines.push_back({ minute * 60 + second, words });
    }
    return lines;
}

// Buang tambahan seperti "(Official Video)" atau "[Lyrics]"
std::wstring CleanTitle(const std::wstring& title) {
    std::wstring out;
    int depth = 0;
    for (wchar_t ch : title) {
        if (ch == L'(' || ch == L'[') ++depth;
        else if (ch == L')' || ch == L']') { if (depth > 0) --depth; }
        else if (depth == 0) out += ch;
    }
    while (!out.empty() && iswspace(out.back())) out.pop_back();
    return out.empty() ? title : out;
}

// Cari lirik di lrclib.net. Jalan di belakang, tidak menahan tombol media.
winrt::fire_and_forget FetchLyrics(std::wstring key, std::wstring title,
                                   std::wstring artist, double duration) {
    co_await winrt::resume_background();
    try {
        HttpClient client;
        client.DefaultRequestHeaders().UserAgent().TryParseAdd(L"MyIsland/0.2");

        const std::wstring clean = CleanTitle(title);
        const std::wstring base = L"https://lrclib.net/api/search?";
        const std::wstring urls[] = {
            base + L"track_name=" + Uri::EscapeComponent(clean).c_str() +
                L"&artist_name=" + Uri::EscapeComponent(artist).c_str(),
            base + L"q=" + Uri::EscapeComponent(clean).c_str(),
        };

        for (int attempt = 0; attempt < 2; ++attempt) {
            auto body = co_await client.GetStringAsync(Uri(urls[attempt]));
            std::wstring best;
            double bestGap = 1e9;
            for (auto const& value : JsonArray::Parse(body)) {
                auto item = value.GetObject();
                auto synced = item.TryLookup(L"syncedLyrics");
                if (!synced || synced.ValueType() != JsonValueType::String) continue;
                const double length = item.GetNamedNumber(L"duration", 0);
                const double gap = duration > 0 ? std::fabs(length - duration) : 0;
                // pencarian bebas harus cocok durasinya, supaya tidak salah lagu
                if (attempt == 1 && (duration <= 0 || gap > 5)) continue;
                if (gap < bestGap) {
                    bestGap = gap;
                    best = synced.GetString().c_str();
                }
            }
            if (!best.empty()) {
                auto parsed = std::make_shared<const std::vector<LyricLine>>(ParseLrc(best));
                std::lock_guard<std::mutex> guard(g_lock);
                if (g_lyricsKey == key) g_lyrics = parsed;
                co_return;
            }
        }
    } catch (const winrt::hresult_error&) {
        // tidak ada internet atau server sibuk: tampil tanpa lirik
    }
}

// Gambar album dalam bentuk byte (JPG/PNG)
std::vector<uint8_t> ReadThumbnail(IRandomAccessStreamReference const& reference) {
    std::vector<uint8_t> bytes;
    if (!reference) return bytes;
    auto stream = reference.OpenReadAsync().get();
    const uint32_t size = static_cast<uint32_t>(stream.Size());
    if (size == 0 || size > 8 * 1024 * 1024) return bytes;
    DataReader reader(stream);
    reader.LoadAsync(size).get();
    bytes.resize(reader.UnconsumedBufferLength());
    reader.ReadBytes(bytes);
    return bytes;
}

void Worker() {
    winrt::init_apartment();
    GlobalSystemMediaTransportControlsSessionManager manager{ nullptr };

    std::wstring trackKey;
    std::shared_ptr<const std::vector<uint8_t>> art;
    int tick = 0;

    std::unique_lock<std::mutex> guard(g_lock);
    while (!g_quit) {
        std::deque<MediaCommand> commands;
        commands.swap(g_commands);
        guard.unlock();

        MediaInfo info;
        try {
            if (!manager)
                manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            auto session = manager.GetCurrentSession();
            if (session) {
                for (MediaCommand c : commands) {
                    if (c == MediaCommand::Toggle) session.TryTogglePlayPauseAsync().get();
                    if (c == MediaCommand::Next) session.TrySkipNextAsync().get();
                    if (c == MediaCommand::Previous) session.TrySkipPreviousAsync().get();
                }
                auto props = session.TryGetMediaPropertiesAsync().get();
                info.available = true;
                info.playing = session.GetPlaybackInfo().PlaybackStatus() ==
                    GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                info.title = props.Title().c_str();
                info.artist = props.Artist().c_str();

                auto timeline = session.GetTimelineProperties();
                double position = std::chrono::duration<double>(timeline.Position()).count();
                const double duration = std::chrono::duration<double>(timeline.EndTime()).count();
                if (info.playing && timeline.LastUpdatedTime().time_since_epoch().count() > 0) {
                    const double age = std::chrono::duration<double>(
                        winrt::clock::now() - timeline.LastUpdatedTime()).count();
                    if (age > 0 && age < 3600) position += age;
                }
                info.position = position;
                info.sampledAt = GetTickCount64();

                const std::wstring key = info.title + L"|" + info.artist;
                const bool changed = key != trackKey;
                if (changed) {
                    trackKey = key;
                    art.reset();
                    tick = 0;
                    {
                        std::lock_guard<std::mutex> lock(g_lock);
                        g_lyricsKey = key;
                        g_lyrics.reset();
                    }
                    if (!info.title.empty()) FetchLyrics(key, info.title, info.artist, duration);
                }
                // gambar sering datang belakangan, jadi dicek ulang tiap 2 detik
                if (tick++ % 4 == 0) {
                    try {
                        auto bytes = ReadThumbnail(props.Thumbnail());
                        if (!bytes.empty() && (!art || *art != bytes))
                            art = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
                    } catch (const winrt::hresult_error&) {
                    }
                }
                info.art = art;
            }
        } catch (const winrt::hresult_error&) {
            // sesi bisa hilang kapan saja (aplikasi ditutup); coba lagi nanti
        }

        guard.lock();
        g_info = info;
        if (info.available) g_info.lyrics = g_lyrics;
        g_wake.wait_for(guard, std::chrono::milliseconds(500),
            [] { return g_quit || !g_commands.empty(); });
    }
}

}  // namespace

void MediaStart() { g_thread = std::thread(Worker); }

void MediaStop() {
    {
        std::lock_guard<std::mutex> guard(g_lock);
        g_quit = true;
    }
    g_wake.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

MediaInfo MediaGet() {
    std::lock_guard<std::mutex> guard(g_lock);
    return g_info;
}

void MediaSend(MediaCommand command) {
    {
        std::lock_guard<std::mutex> guard(g_lock);
        g_commands.push_back(command);
    }
    g_wake.notify_all();
}