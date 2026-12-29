cmake_minimum_required(VERSION 3.20)
project(MyIsland LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(MyIsland WIN32 main.cpp media.cpp settings.cpp shelf.cpp)
target_link_libraries(MyIsland PRIVATE d3d11 dxgi d2d1 dwrite dcomp winmm windowsapp user32 gdi32 shell32 advapi32 dwmapi windowscodecs ole32)

if(MSVC)
  target_compile_options(MyIsland PRIVATE /W3 /utf-8 /EHsc)
endif()