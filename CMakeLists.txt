cmake_minimum_required(VERSION 3.20)
project(Akasha LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(Akasha WIN32
    main.cpp
    features/media/media.cpp
    features/settings/settings.cpp
    features/shelf/shelf.cpp
)

target_link_libraries(Akasha PRIVATE d3d11 dxgi d2d1 dwrite dcomp winmm windowsapp user32 gdi32 shell32 advapi32 dwmapi windowscodecs ole32)

if(MSVC)
  target_compile_options(Akasha PRIVATE /W3 /utf-8 /EHsc)
endif()