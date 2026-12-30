cmake_minimum_required(VERSION 3.25)
project(Sonaris VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
add_compile_options(/W4 /utf-8 /permissive-)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

add_library(dsp STATIC src/dsp/effects.cpp)

enable_testing()
add_executable(test_dsp tests/test_dsp.cpp)
target_link_libraries(test_dsp PRIVATE dsp)
add_test(NAME dsp COMMAND test_dsp)

add_executable(Sonaris WIN32
    src/app/main.cpp
    src/app/settings.cpp
    src/audio/devices.cpp
    src/audio/engine.cpp
    src/audio/sidetone.cpp
    src/ui/gfx.cpp
    src/ui/window.cpp
    src/app/app.rc)
target_link_libraries(Sonaris PRIVATE dsp
    WindowsApp avrt dwmapi d3d11 d2d1 dwrite dxguid shell32 user32 gdi32 ole32 advapi32 setupapi hid)
# The manifest comes from app.rc.
target_link_options(Sonaris PRIVATE /MANIFEST:NO)
