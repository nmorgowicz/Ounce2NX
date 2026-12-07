# The Ounce2NX desktop app (borealis on SDL2): Linux, Windows and macOS.
#
#   scripts/build-gui.sh            -> build/gui/ounce2nx-gui (+ resources/, engine/)
#
# It shares the settings app's look (src/settings/kit.*) and its desktop
# script driver (script.*). borealis comes from scripts/fetch-borealis.sh,
# the file pickers from scripts/fetch-pfd.sh, the typeface (IBM Plex) from
# scripts/fetch-fonts.sh. borealis's own fonts are the console's: they do
# not go into this app.
cmake_minimum_required(VERSION 3.20)

get_filename_component(O2N_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(BOREALIS_DIR "${O2N_ROOT}/external/borealis" CACHE PATH "borealis checkout")
set(BOREALIS_LIBRARY "${BOREALIS_DIR}/library")
set(PFD_DIR "${O2N_ROOT}/external/portable-file-dialogs" CACHE PATH "portable-file-dialogs")
if(NOT EXISTS "${BOREALIS_LIBRARY}/CMakeLists.txt")
    message(FATAL_ERROR "No borealis at ${BOREALIS_DIR}: run ./scripts/fetch-borealis.sh")
endif()
if(NOT EXISTS "${PFD_DIR}/portable-file-dialogs.h")
    message(FATAL_ERROR "No portable-file-dialogs at ${PFD_DIR}: run ./scripts/fetch-pfd.sh")
endif()
set(O2N_FONTS "${O2N_ROOT}/external/fonts" CACHE PATH "IBM Plex fonts")
if(NOT EXISTS "${O2N_FONTS}/IBMPlexSans-Regular.ttf")
    message(FATAL_ERROR "No fonts at ${O2N_FONTS}: run ./scripts/fetch-fonts.sh")
endif()

# The system's SDL2 on Linux; borealis's own copy elsewhere.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(O2N_GUI_SYSTEM_SDL2_DEFAULT ON)
else()
    set(O2N_GUI_SYSTEM_SDL2_DEFAULT OFF)
endif()
option(O2N_GUI_SYSTEM_SDL2 "use the system's SDL2" ${O2N_GUI_SYSTEM_SDL2_DEFAULT})

set(PLATFORM_DESKTOP ON CACHE BOOL "desktop" FORCE)
set(USE_SDL2 ON CACHE BOOL "using sdl2" FORCE)
set(USE_SYSTEM_SDL2 ${O2N_GUI_SYSTEM_SDL2} CACHE BOOL "system SDL2" FORCE)
set(USE_SYSTEM_FMT OFF CACHE BOOL "")
set(USE_SYSTEM_TINYXML2 OFF CACHE BOOL "")
set(USE_SYSTEM_TWEENY OFF CACHE BOOL "")
# No console window behind the app on Windows.
set(WIN32_TERMINAL OFF CACHE BOOL "" FORCE)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
include(CMakeDependentOption)
include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)
include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)
if(MSVC)
    # borealis's toolchain.cmake sets GCC flags (-O3 -Wall); restore MSVC defaults.
    set(CMAKE_CXX_FLAGS_RELEASE "/MD /O2 /Ob2 /DNDEBUG")
    set(CMAKE_CXX_FLAGS_DEBUG "/MDd /Zi /Ob0 /Od /RTC1")
    string(REPLACE "/MD" "/MT" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    string(REPLACE "/MDd" "/MTd" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
endif()

project(o2n_gui C CXX)
if(MSVC)
    set(CMAKE_CXX_STANDARD 20)
    add_compile_options(/utf-8)
else()
    set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

file(STRINGS "${O2N_ROOT}/include/o2n/version.h" O2N_VERSION_LINE REGEX "O2N_VERSION")
string(REGEX MATCH "\"([^\"]+)\"" _ "${O2N_VERSION_LINE}")
set(O2N_VERSION "${CMAKE_MATCH_1}")

# Resources are read from ./resources/; the app changes to its own folder.
set(BRLS_RESOURCES_DIR ".")
add_subdirectory("${BOREALIS_LIBRARY}" borealis EXCLUDE_FROM_ALL)
if(MSVC)
    if(TARGET yogacore)
        target_compile_options(yogacore PRIVATE /WX- /W0)
    endif()
    target_compile_definitions(borealis PUBLIC BOREALIS_USE_STD_THREAD=1)
    target_compile_options(borealis PRIVATE /std:c++20 /W0)
    target_include_directories(borealis PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/win_compat")
endif()
if(MSVC AND TARGET yogacore)
    target_compile_options(yogacore PRIVATE /WX-)
>>>>>>> 0d8552a3ca40fd125f59aee7049b484d8ababfae
endif()
# Our notification manager in place of borealis's GPL-3.0 one.
include("${O2N_ROOT}/src/borealis_notify/notification_manager.cmake")

# --- resources next to the executable ---------------------------------------
set(O2N_RES "${CMAKE_BINARY_DIR}/resources")
set(O2N_RES_STAMP "${CMAKE_BINARY_DIR}/resources.stamp")
set(O2N_SETTINGS_SRC "${O2N_ROOT}/src/settings")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB O2N_LICENSE_TEXTS CONFIGURE_DEPENDS "${O2N_ROOT}/third_party/licenses/*.txt")
list(APPEND O2N_LICENSE_TEXTS "${O2N_ROOT}/scripts/collect-licenses.py")
add_custom_command(OUTPUT "${O2N_RES_STAMP}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/i18n/en-US" "${O2N_RES}/i18n/en-US"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/material" "${O2N_RES}/material"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/img/sys" "${O2N_RES}/img/sys"
    # borealis loads font/font.ttf as its regular face; desk.cpp the others.
    COMMAND ${CMAKE_COMMAND} -E make_directory "${O2N_RES}/font"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexSans-Regular.ttf" "${O2N_RES}/font/font.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexSans-SemiBold.ttf" "${O2N_RES}/font/semibold.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexMono-Regular.ttf" "${O2N_RES}/font/mono.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${O2N_SETTINGS_SRC}/res" "${O2N_RES}"
    # The licences of what the app contains, with their index
    # (scripts/collect-licenses.py, docs/licences.md). The AppImage adds
    # those of what it carries besides.
    COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/collect-licenses.py" gui
            --out "${O2N_RES}/licenses"
    COMMAND ${CMAKE_COMMAND} -E touch "${O2N_RES_STAMP}"
    DEPENDS "${O2N_SETTINGS_SRC}/res/img/o2n_icon.png" "${O2N_FONTS}/IBMPlexSans-Regular.ttf"
            ${O2N_LICENSE_TEXTS}
    COMMENT "Assembling the desktop app's resources")
# The download helper: shipped with the app, never taken from a checkout.
set(O2N_FETCH "${CMAKE_BINARY_DIR}/engine/o2n_fetch.py")
add_custom_command(OUTPUT "${O2N_FETCH}"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_ROOT}/tools/engine/o2n_fetch.py" "${O2N_FETCH}"
    DEPENDS "${O2N_ROOT}/tools/engine/o2n_fetch.py"
    COMMENT "Copying the download helper")
add_custom_target(o2n_gui_resources DEPENDS "${O2N_RES_STAMP}" "${O2N_FETCH}")

# --- the app ----------------------------------------------------------------
set(O2N_GUI_EXTRA_SOURCES "")
if(WIN32)
    set(O2N_WIN_ICO "${CMAKE_BINARY_DIR}/ounce2nx.ico")
    add_custom_command(OUTPUT "${O2N_WIN_ICO}"
        COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/make-win-icon.py"
                "${O2N_SETTINGS_SRC}/res/img/o2n_icon.png" "${O2N_WIN_ICO}"
        DEPENDS "${O2N_SETTINGS_SRC}/res/img/o2n_icon.png" "${O2N_ROOT}/scripts/make-win-icon.py"
        COMMENT "Generating Windows application icon")
    add_custom_target(o2n_gui_icon DEPENDS "${O2N_WIN_ICO}")
    list(APPEND O2N_GUI_EXTRA_SOURCES ounce2nx.rc)
endif()
add_executable(ounce2nx-gui
    main.cpp
    app.cpp
    engine.cpp
    json.cpp
    pick.cpp
    proc.cpp
    tasks.cpp
    widgets.cpp
    desk.cpp
    setup_tab.cpp
    games_tab.cpp
    icon.cpp
    console_tab.cpp
    log_tab.cpp
    settings_tab.cpp
    ${O2N_SETTINGS_SRC}/kit.cpp
    ${O2N_SETTINGS_SRC}/script.cpp
    ${O2N_GUI_EXTRA_SOURCES})
add_dependencies(ounce2nx-gui o2n_gui_resources)
if(WIN32)
    add_dependencies(ounce2nx-gui o2n_gui_icon)
    set_target_properties(ounce2nx-gui PROPERTIES OUTPUT_NAME "Ounce2NX")
    target_include_directories(ounce2nx-gui PRIVATE "${CMAKE_BINARY_DIR}")
endif()
# The exe next to resources/ and engine/: every configuration, since the
# Visual Studio generator adds a per-config folder otherwise.
set_target_properties(ounce2nx-gui PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}")
target_include_directories(ounce2nx-gui PRIVATE ${O2N_SETTINGS_SRC} ${PFD_DIR}
    ${O2N_ROOT}/third_party/stb)
target_compile_definitions(ounce2nx-gui PRIVATE O2N_UI_DESKTOP=1 O2N_UI_VERSION="${O2N_VERSION}")
if(MSVC)
    target_compile_options(ounce2nx-gui PRIVATE /W3 /utf-8)
else()
    target_compile_options(ounce2nx-gui PRIVATE -Wall -Wno-unused-parameter)
endif()
target_link_libraries(ounce2nx-gui PRIVATE borealis)
if(WIN32)
    target_link_libraries(ounce2nx-gui PRIVATE ole32 shell32 uuid)
endif()
if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(ounce2nx-gui PRIVATE Threads::Threads)
endif()
