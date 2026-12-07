cmake_minimum_required(VERSION 3.21)
project(TornadoXP LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(XPSDK "${CMAKE_SOURCE_DIR}/third_party/XPSDK/SDK")

add_library(TornadoXP MODULE
    src/main.cpp
    src/art.cpp
    src/tornado.cpp
    src/preview.cpp
    src/ui.cpp
    src/wxlab.cpp
    src/motion.cpp
    src/feed.cpp
    src/storms.cpp
    src/map.cpp
    src/sender.cpp
    src/radarstorms.cpp
    src/stormfind.cpp
    src/radar.cpp
    src/dsfroads.cpp
    src/roads.cpp
    src/outlook.cpp
    src/brain.cpp
    src/radio_play.cpp
    src/flight_model.cpp
    src/flight.cpp
    src/roar.cpp
    src/sirens.cpp
    src/radarwin.cpp
    src/settings.cpp)

# LZMA SDK (7-Zip, public domain): unpacks the 7z-compressed X-Plane scenery tiles (DSF) for the road network.
add_library(tx_lzma STATIC
    third_party/lzma/7zAlloc.c third_party/lzma/7zArcIn.c third_party/lzma/7zBuf.c
    third_party/lzma/7zCrc.c third_party/lzma/7zCrcOpt.c third_party/lzma/7zDec.c third_party/lzma/7zStream.c
    third_party/lzma/Alloc.c third_party/lzma/Bcj2.c third_party/lzma/Bra.c third_party/lzma/Bra86.c
    third_party/lzma/BraIA64.c third_party/lzma/CpuArch.c third_party/lzma/Delta.c third_party/lzma/Lzma2Dec.c
    third_party/lzma/LzmaDec.c third_party/lzma/Ppmd7.c third_party/lzma/Ppmd7Dec.c)
target_include_directories(tx_lzma PUBLIC third_party/lzma)
set_property(TARGET tx_lzma PROPERTY POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    set_property(TARGET tx_lzma PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_definitions(tx_lzma PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
target_link_libraries(TornadoXP PRIVATE tx_lzma)

# Official SDK only: objects through XPLMInstance, clouds through the weather API. No 3-D drawing callbacks or
# shaders; OpenGL only inside our own 2-D window's draw function (the Radar Station, docs/PLAN_radar_window.md). macOS should be possible, but its build isn't set up yet.
if(APPLE)
    message(FATAL_ERROR "TornadoXP: the macOS build is not set up yet (Windows and Linux only for now).")
endif()

# the radar worker thread (radarstorms.cpp)
find_package(Threads REQUIRED)
target_link_libraries(TornadoXP PRIVATE Threads::Threads)
find_package(OpenGL REQUIRED)
target_link_libraries(TornadoXP PRIVATE OpenGL::GL)
target_include_directories(TornadoXP PRIVATE src third_party/stb "${XPSDK}/CHeaders/XPLM" "${XPSDK}/CHeaders/Widgets")
target_compile_definitions(TornadoXP PRIVATE
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM302=1 XPLM303=1 XPLM400=1 XPLM410=1 XPLM420=1)
set_target_properties(TornadoXP PROPERTIES PREFIX "" SUFFIX ".xpl" OUTPUT_NAME "TornadoXP")

if(WIN32)
    target_compile_definitions(TornadoXP PRIVATE IBM=1 APL=0 LIN=0 NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(TornadoXP PRIVATE "${XPSDK}/Libraries/Win/XPLM_64.lib" "${XPSDK}/Libraries/Win/XPWidgets_64.lib")
    set_property(TARGET TornadoXP PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TornadoXP PRIVATE /W3 /utf-8)
    set(XP_PLATFORM_DIR win_x64)
else()
    target_compile_definitions(TornadoXP PRIVATE IBM=0 APL=0 LIN=1)
    target_compile_options(TornadoXP PRIVATE -fvisibility=hidden -fPIC)
    set(XP_PLATFORM_DIR lin_x64)
endif()

# Offline radar tool (no X-Plane SDK): crops MRMS scans into scenario frames; later the storm finder report.
add_executable(tornadoxp_radar src/radar_cli.cpp src/radar_report.cpp src/radar_bake.cpp src/radar.cpp src/stormfind.cpp)
target_include_directories(tornadoxp_radar PRIVATE src third_party/stb)
set_target_properties(tornadoxp_radar PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
if(WIN32)
    target_compile_definitions(tornadoxp_radar PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_property(TARGET tornadoxp_radar PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(tornadoxp_radar PRIVATE /W3 /utf-8)
endif()

# Live feed helper (docs/PLAN_livefeed_cpp.md): started hidden by the plugin for "Go live", keeps <plugin>/live/ up to
# date. A separate program so a network hang or crash can never stall X-Plane. Windows: WinHTTP; Linux: libcurl
# loaded at run time.
add_executable(tornadoxp_live tools/live/live_main.cpp tools/live/live_util.cpp tools/live/live_http.cpp
    tools/live/live_warn.cpp tools/live/live_warn_backup.cpp tools/live/live_outlook.cpp tools/live/live_radar.cpp src/radar.cpp)
target_include_directories(tornadoxp_live PRIVATE src third_party/stb tools/live)
set_target_properties(tornadoxp_live PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
target_link_libraries(tornadoxp_live PRIVATE Threads::Threads)
if(WIN32)
    target_compile_definitions(tornadoxp_live PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(tornadoxp_live PRIVATE winhttp)
    set_property(TARGET tornadoxp_live PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(tornadoxp_live PRIVATE /W3 /utf-8)
else()
    target_link_libraries(tornadoxp_live PRIVATE ${CMAKE_DL_LIBS})
endif()

# Headless test of the feed / radar / outlook gate / storms / brain code on a historical scenario, without X-Plane:
# tornadoxp_headless <repo> <scenario> <start> <end> <lat> <lon> [key=value ...] [--seeds N]
# (compiled as if it were the XPLM library, XPLM=1, so it can supply stand-ins for the few X-Plane calls used)
add_executable(tornadoxp_headless tools/headless/headless.cpp src/feed.cpp src/storms.cpp src/radarstorms.cpp
    src/stormfind.cpp src/radar.cpp src/outlook.cpp src/brain.cpp src/radio_play.cpp)
target_include_directories(tornadoxp_headless PRIVATE src third_party/stb "${XPSDK}/CHeaders/XPLM")
target_compile_definitions(tornadoxp_headless PRIVATE XPLM=1 TX_RADIO_FAKE=1
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM302=1 XPLM303=1 XPLM400=1 XPLM410=1 XPLM420=1)
target_link_libraries(tornadoxp_headless PRIVATE Threads::Threads)
set_target_properties(tornadoxp_headless PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
if(WIN32)
    target_compile_definitions(tornadoxp_headless PRIVATE IBM=1 APL=0 LIN=0 NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    set_property(TARGET tornadoxp_headless PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(tornadoxp_headless PRIVATE /W3 /utf-8)
else()
    target_compile_definitions(tornadoxp_headless PRIVATE IBM=0 APL=0 LIN=1)
endif()

# Offline check of the DSF road reader: tornadoxp_roads <tile.dsf>
add_executable(tornadoxp_roads src/roads_cli.cpp src/dsfroads.cpp)
target_include_directories(tornadoxp_roads PRIVATE src)
target_link_libraries(tornadoxp_roads PRIVATE tx_lzma)
set_target_properties(tornadoxp_roads PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
if(WIN32)
    target_compile_definitions(tornadoxp_roads PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_property(TARGET tornadoxp_roads PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(tornadoxp_roads PRIVATE /W3 /utf-8)
endif()

# Towns from X-Plane's street network (siren placement): tornadoxp_towns <Earth nav data> <out.json> [box] [opts]
add_executable(tornadoxp_towns tools/towns.cpp src/dsfroads.cpp)
target_include_directories(tornadoxp_towns PRIVATE src)
target_link_libraries(tornadoxp_towns PRIVATE tx_lzma)
set_target_properties(tornadoxp_towns PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
if(WIN32)
    target_compile_definitions(tornadoxp_towns PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_property(TARGET tornadoxp_towns PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(tornadoxp_towns PRIVATE /W3 /utf-8)
endif()

# Offline test of the flight effects model: tools/headless/flytest.cpp -> build/tools/tornadoxp_flytest.exe
add_executable(tornadoxp_flytest tools/headless/flytest.cpp src/flight_model.cpp)
target_include_directories(tornadoxp_flytest PRIVATE src)
set_target_properties(tornadoxp_flytest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
if(WIN32)
    set_property(TARGET tornadoxp_flytest PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Weather radio (src/radio): warning text -> weather-radio style audio. The plugin reads warnings near the aircraft
# with it (radio_play.cpp); also a test window (tornadoxp_radio.exe: paste, generate, play) and a command-line
# version. Speech is Windows SAPI (Linux: the plugin's radio is off for now).
if(WIN32)
    add_library(nwr_radio STATIC src/radio/nwr_text.cpp src/radio/nwr_audio.cpp src/radio/nwr_tts_win.cpp)
    target_include_directories(nwr_radio PUBLIC src/radio)
    target_link_libraries(nwr_radio PUBLIC sapi ole32)
    add_executable(tornadoxp_radio WIN32 src/radio/radio_gui.cpp)
    target_link_libraries(tornadoxp_radio PRIVATE nwr_radio winmm comctl32 shell32)
    add_executable(tornadoxp_radio_cli src/radio/radio_cli.cpp)
    target_link_libraries(tornadoxp_radio_cli PRIVATE nwr_radio)
    foreach(t nwr_radio tornadoxp_radio tornadoxp_radio_cli)
        target_compile_definitions(${t} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
        set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(${t} PRIVATE /W3 /utf-8)
    endforeach()
    set_target_properties(tornadoxp_radio tornadoxp_radio_cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools$<0:>")
    target_link_libraries(TornadoXP PRIVATE nwr_radio)
endif()

# Fat-plugin layout: <build>/TornadoXP/<platform>_x64/TornadoXP.xpl
set_target_properties(TornadoXP PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/TornadoXP/${XP_PLATFORM_DIR}$<0:>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/TornadoXP/${XP_PLATFORM_DIR}$<0:>")
