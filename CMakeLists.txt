cmake_minimum_required(VERSION 3.20)
# version: src/common/hhk_version.h (shared with the Visual Studio solution)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/src/common/hhk_version.h" HHK_VERSION_LINE REGEX "#define HHK_VERSION \"")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" HHK_VERSION "${HHK_VERSION_LINE}")
project(HandHeightKey VERSION ${HHK_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Only the OpenXR headers are needed (third_party/openxr, release-1.1.43).
set(OPENXR_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/openxr/include)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# 64-bit only (layer, companion app, installer).
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "HandHeightKey is 64-bit only - configure with: cmake -B build -A x64")
endif()

set(COMMON_DEFS WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)

# ---- OpenXR API layer
set(LAYER XR_APILAYER_NOVENDOR_handheightkey)
add_library(${LAYER} SHARED src/layer/hand_height_key.cpp)
# The DLL name must match "library_path" in the JSON manifest - no "lib" prefix (MinGW adds one).
set_target_properties(${LAYER} PROPERTIES PREFIX "")
target_include_directories(${LAYER} PRIVATE src/common ${OPENXR_INCLUDE_DIR})
target_compile_definitions(${LAYER} PRIVATE ${COMMON_DEFS})
target_link_libraries(${LAYER} PRIVATE user32 advapi32 shell32 ole32 winmm)

if(MSVC)
    target_compile_options(${LAYER} PRIVATE /W4 /permissive-)
endif()

# DLL and exe land in the same folder (build/bin/<Config>), plus the layer manifest.
# The ini lives in %LOCALAPPDATA%\HandHeightKey and is created with defaults on first start.
foreach(f XR_APILAYER_NOVENDOR_handheightkey.json)
    add_custom_command(TARGET ${LAYER} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/${f} $<TARGET_FILE_DIR:${LAYER}>)
endforeach()

# ---- Layer self-test (mock runtime under the layer): ctest --test-dir build -C Release
option(HHK_BUILD_TESTS "Build the layer self-test" ON)
if(HHK_BUILD_TESTS)
    enable_testing()
    add_executable(layer_selftest tests/layer_selftest.cpp)
    target_include_directories(layer_selftest PRIVATE src/common ${OPENXR_INCLUDE_DIR})
    target_compile_definitions(layer_selftest PRIVATE ${COMMON_DEFS})
    target_link_libraries(layer_selftest PRIVATE advapi32 winmm)
    add_test(NAME layer_selftest COMMAND layer_selftest $<TARGET_FILE:${LAYER}>)
endif()

# ---- Companion GUI
add_executable(HandHeightKeyCompanion WIN32 src/gui/hhk_gui.cpp src/gui/hhk_gui.rc)
target_include_directories(HandHeightKeyCompanion PRIVATE src/common)
target_compile_definitions(HandHeightKeyCompanion PRIVATE ${COMMON_DEFS})
target_link_libraries(HandHeightKeyCompanion PRIVATE user32 gdi32 advapi32 comctl32 comdlg32 winmm gdiplus shell32)
if(MSVC)
    # the manifest comes from hhk_gui.rc - a second, linker-generated one would clash with it
    target_link_options(HandHeightKeyCompanion PRIVATE /MANIFEST:NO)
    target_compile_options(HandHeightKeyCompanion PRIVATE /utf-8)  # UI texts contain · ✓ → …
endif()

if(MSVC)
    target_compile_options(HandHeightKeyCompanion PRIVATE /W4 /permissive-)
endif()

# ---- Installer (Inno Setup 6.3+ or 7):  cmake --build build --config Release --target installer
find_program(ISCC_EXECUTABLE ISCC
    PATHS "C:/Program Files (x86)/Inno Setup 6" "C:/Program Files/Inno Setup 6"
          "C:/Program Files/Inno Setup 7" "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
          "$ENV{LOCALAPPDATA}/Programs/Inno Setup 7")
if(ISCC_EXECUTABLE)
    add_custom_target(installer
        COMMAND "${ISCC_EXECUTABLE}" /Q
                "/DBuildDir=$<TARGET_FILE_DIR:${LAYER}>"
                "/DOutputDir=${CMAKE_BINARY_DIR}/installer"
                "/DAppVersion=${PROJECT_VERSION}"
                "${CMAKE_SOURCE_DIR}/installer/HandHeightKey.iss"
        DEPENDS ${LAYER} HandHeightKeyCompanion
        COMMENT "Building installer -> ${CMAKE_BINARY_DIR}/installer"
        VERBATIM)
else()
    message(STATUS "Inno Setup (ISCC.exe) not found - the 'installer' target is not available")
endif()
