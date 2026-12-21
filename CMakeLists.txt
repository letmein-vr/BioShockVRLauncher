cmake_minimum_required(VERSION 3.20)
project(BioShockVRLauncher VERSION 1.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the exe runs without the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
add_compile_options(/utf-8 /MP)

set(ASSETS_DIR "${CMAKE_SOURCE_DIR}/assets")
configure_file(src/app.rc.in "${CMAKE_BINARY_DIR}/app.rc" @ONLY)
set_source_files_properties("${CMAKE_BINARY_DIR}/app.rc" PROPERTIES
    OBJECT_DEPENDS "${ASSETS_DIR}/background.png;${ASSETS_DIR}/app.ico")

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR})

add_executable(BioShockVRLauncher WIN32 src/main.cpp src/core.cpp "${CMAKE_BINARY_DIR}/app.rc")
set_target_properties(BioShockVRLauncher PROPERTIES OUTPUT_NAME "BioShock VR")
target_compile_definitions(BioShockVRLauncher PRIVATE LAUNCHER_VERSION="${PROJECT_VERSION}")
target_compile_options(BioShockVRLauncher PRIVATE /W4)
target_include_directories(BioShockVRLauncher PRIVATE src)
target_link_libraries(BioShockVRLauncher PRIVATE imgui d3d11 dxgi windowscodecs dwmapi shell32 comdlg32 ole32 advapi32)
