// Rak file: menyimpan lokasi file sementara (file asli tidak disalin atau dipindah)
#pragma once
#include <windows.h>
#include <string>
#include <vector>

constexpr size_t kShelfMax = 5;
extern std::vector<std::wstring> g_shelf;

// onDrag(true) saat file diseret ke island, onDrag(false) saat keluar atau dilepas
void ShelfRegister(HWND hwnd, void (*onDrag)(bool), bool (*enabled)());
void ShelfUnregister(HWND hwnd);
void ShelfDragOut(HWND hwnd, const std::wstring& path);