cmake_minimum_required(VERSION 3.25)

project(AlwaysOnTop VERSION 0.9.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

configure_file(
    include/AlwaysOnTop/Version.h.in
    ${CMAKE_BINARY_DIR}/generated/AlwaysOnTop/Version.h
    @ONLY
)

# Hook DLLs only load into processes of their own bitness, so 32-bit apps need a
# 32-bit hook DLL and a 32-bit process to install it. The main (x64) build
# configures this same project once more for Win32 to get those two.
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(AOT_HOOK_PREFIX "AlwaysOnTopHook32")
    # Machines often lack the 32-bit Visual C++ runtime.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    set(AOT_HOOK_PREFIX "AlwaysOnTopHook")
endif()

add_library(AlwaysOnTopHook SHARED
    src/hook/dllmain.cpp
    src/hook/HookDll.cpp
    src/common/GlyphBitmap.cpp
)

target_include_directories(AlwaysOnTopHook PRIVATE include)
target_compile_definitions(AlwaysOnTopHook PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_link_libraries(AlwaysOnTopHook PRIVATE user32 gdi32)

# Named per-version rather than a fixed "AlwaysOnTopHook.dll": this DLL is
# injected via global hooks into essentially every window-owning process on
# the desktop, and Windows only releases each process's mapping of it lazily
# (the next time that process happens to pump a hook-relevant message, which
# for idle background processes may not be for a long time). A self-update
# that unhooks and then tries to rename/replace the DLL in place can hit
# ERROR_ACCESS_DENIED for as long as any other process still has the old copy
# mapped. Giving each version its own filename means an update only ever adds
# a new file rather than touching one still in use elsewhere.
set_target_properties(AlwaysOnTopHook PROPERTIES OUTPUT_NAME "${AOT_HOOK_PREFIX}-${PROJECT_VERSION}")

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    add_executable(AlwaysOnTopHelper32 WIN32 src/helper32/main.cpp)
    target_include_directories(AlwaysOnTopHelper32 PRIVATE include ${CMAKE_BINARY_DIR}/generated)
    target_compile_definitions(AlwaysOnTopHelper32 PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_link_libraries(AlwaysOnTopHelper32 PRIVATE user32 shell32)
    set_target_properties(AlwaysOnTopHelper32 PROPERTIES OUTPUT_NAME "AlwaysOnTopHelper32-${PROJECT_VERSION}")
    return()
endif()

include(ExternalProject)
set(AOT_X86_DIR "${CMAKE_BINARY_DIR}/x86/bin")
set(AOT_X86_FILES
    "${AOT_X86_DIR}/AlwaysOnTopHelper32-${PROJECT_VERSION}.exe"
    "${AOT_X86_DIR}/AlwaysOnTopHook32-${PROJECT_VERSION}.dll"
)
ExternalProject_Add(AlwaysOnTopX86
    SOURCE_DIR "${CMAKE_SOURCE_DIR}"
    PREFIX "${CMAKE_BINARY_DIR}/x86"
    BINARY_DIR "${CMAKE_BINARY_DIR}/x86/build"
    CMAKE_GENERATOR "${CMAKE_GENERATOR}"
    CMAKE_GENERATOR_PLATFORM Win32
    CMAKE_ARGS "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE=${AOT_X86_DIR}"
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release
    INSTALL_COMMAND ""
    BUILD_ALWAYS TRUE
    BUILD_BYPRODUCTS ${AOT_X86_FILES}
)

configure_file(resources/Helper32.rc.in ${CMAKE_BINARY_DIR}/generated/Helper32.rc @ONLY)
set_source_files_properties(${CMAKE_BINARY_DIR}/generated/Helper32.rc PROPERTIES OBJECT_DEPENDS "${AOT_X86_FILES}")

add_executable(AlwaysOnTop WIN32
    src/host/main.cpp
    src/common/GlyphBitmap.cpp
    src/host/DonateWindow.h
    src/host/DonateWindow.cpp
    src/host/DrawnWindow.h
    src/host/DrawnWindow.cpp
    src/host/Helper32.h
    src/host/Helper32.cpp
    src/host/Hotkeys.h
    src/host/Hotkeys.cpp
    src/host/ManagedWindows.h
    src/host/ManagedWindows.cpp
    src/host/ManageWindow.h
    src/host/ManageWindow.cpp
    src/host/Settings.h
    src/host/Settings.cpp
    src/host/SettingsWindow.h
    src/host/SettingsWindow.cpp
    src/host/Theme.h
    src/host/Theme.cpp
    src/host/Updater.h
    src/host/Updater.cpp
    src/host/WindowRules.h
    src/host/WindowRules.cpp
    resources/AlwaysOnTop.rc
    ${CMAKE_BINARY_DIR}/generated/Helper32.rc
)

target_include_directories(AlwaysOnTop PRIVATE include resources ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(AlwaysOnTop PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_link_libraries(AlwaysOnTop PRIVATE user32 shell32 comctl32 dwmapi uxtheme shcore winhttp version d2d1 dwrite oleacc ole32 oleaut32 propsys windowscodecs)

# The manifest is embedded manually via RT_MANIFEST in AlwaysOnTop.rc (for
# Common Controls v6 + DPI awareness); disable the linker's own manifest
# generation so it doesn't collide with resource id 1.
if(MSVC)
    set_target_properties(AlwaysOnTop PROPERTIES LINK_FLAGS "/MANIFEST:NO")
endif()

add_dependencies(AlwaysOnTop AlwaysOnTopHook AlwaysOnTopX86)

add_custom_command(TARGET AlwaysOnTop POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:AlwaysOnTopHook>
        $<TARGET_FILE_DIR:AlwaysOnTop>
    COMMENT "Copy AlwaysOnTopHook.dll next to AlwaysOnTop.exe"
)