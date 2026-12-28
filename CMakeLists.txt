cmake_minimum_required(VERSION 3.21)

project(FolderScanner VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "FolderScanner targets Windows (Win32 directory APIs).")
endif()

option(FOLDER_SCANNER_BUILD_TESTS "Build black-box, white-box tests and benchmark" ON)
option(FOLDER_SCANNER_BUILD_UI "Build the Qt Widgets demo application when Qt6 is available" ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

function(folder_scanner_map_prefix target from to)
    if(MSVC)
        target_compile_options(${target} PRIVATE "/pathmap:${from}=${to}")
    else()
        target_compile_options(${target} PRIVATE "-ffile-prefix-map=${from}=${to}")
    endif()
endfunction()

function(folder_scanner_apply_project_settings target)
    target_compile_definitions(${target} PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
    )
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    # 构建产物中不写入源码绝对路径。
    folder_scanner_map_prefix(${target} "${CMAKE_SOURCE_DIR}" ".")
endfunction()

# 核心静态库：不导出符号，便于白盒测试直接链接内部实现。
add_library(FolderScannerCore STATIC
    src/PathUtils.cpp
    src/ScanTask.cpp
)
add_library(FolderScanner::Core ALIAS FolderScannerCore)
target_include_directories(FolderScannerCore
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(FolderScannerCore PRIVATE FOLDER_SCANNER_STATIC)
folder_scanner_apply_project_settings(FolderScannerCore)

# DLL 门面：只包含 C ABI 适配层，核心通过静态库链入。
add_library(FolderScanner SHARED
    src/ScannerApi.cpp
)
add_library(FolderScanner::FolderScanner ALIAS FolderScanner)
target_include_directories(FolderScanner
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(FolderScanner PRIVATE FOLDER_SCANNER_BUILD)
target_link_libraries(FolderScanner PRIVATE FolderScannerCore)
if(MINGW)
    # 让 DLL 只依赖 Windows 系统 DLL，调用方无需额外携带 MinGW 运行库。
    target_link_options(FolderScanner PRIVATE
        -static
        -static-libgcc
        -static-libstdc++
    )
endif()
set_target_properties(FolderScanner PROPERTIES
    OUTPUT_NAME "FolderScanner"
    PREFIX ""
)
folder_scanner_apply_project_settings(FolderScanner)

include(GNUInstallDirs)
install(TARGETS FolderScanner
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)
install(FILES
    include/folder_scanner/ScannerApi.h
    include/folder_scanner/Scanner.hpp
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/folder_scanner"
)

if(FOLDER_SCANNER_BUILD_TESTS)
    enable_testing()

    add_executable(FolderScannerTests tests/scanner_tests.cpp)
    target_link_libraries(FolderScannerTests PRIVATE FolderScanner)
    folder_scanner_apply_project_settings(FolderScannerTests)

    add_executable(FolderScannerWhiteBoxTests tests/whitebox_tests.cpp)
    target_include_directories(FolderScannerWhiteBoxTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(FolderScannerWhiteBoxTests PRIVATE FolderScannerCore)
    folder_scanner_apply_project_settings(FolderScannerWhiteBoxTests)

    add_executable(FolderScannerBench tests/scanner_bench.cpp)
    target_link_libraries(FolderScannerBench PRIVATE FolderScanner psapi)
    folder_scanner_apply_project_settings(FolderScannerBench)

    add_test(NAME black_box COMMAND FolderScannerTests)
    add_test(NAME white_box COMMAND FolderScannerWhiteBoxTests)
endif()

if(FOLDER_SCANNER_BUILD_UI)
    find_package(Qt6 6.5 QUIET COMPONENTS Widgets)
    if(Qt6_FOUND)
        get_filename_component(FOLDER_SCANNER_QT_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
        qt_add_executable(FolderScannerUi WIN32
            app/main.cpp
            app/MainWindow.h
            app/MainWindow.cpp
            app/FileTableHeaderView.h
            app/FileTableHeaderView.cpp
            app/FileTableModel.h
                    app/FileTableModel.cpp
                    app/UiFormat.h
                    app/Elevation.h
                    app/Elevation.cpp
                )
                set_target_properties(FolderScannerUi PROPERTIES AUTOMOC ON)
        target_include_directories(FolderScannerUi PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app")
        target_link_libraries(FolderScannerUi PRIVATE Qt6::Widgets FolderScanner dwmapi shell32 advapi32)
        folder_scanner_apply_project_settings(FolderScannerUi)
        folder_scanner_map_prefix(FolderScannerUi "${FOLDER_SCANNER_QT_PREFIX}" "Qt")

        if(FOLDER_SCANNER_BUILD_TESTS)
            find_package(Qt6 6.5 QUIET COMPONENTS Test)
            if(TARGET Qt6::Test)
                add_executable(FolderScannerUiTests
                    tests/ui_tests.cpp
                    app/FileTableHeaderView.h
                    app/FileTableHeaderView.cpp
                    app/FileTableModel.h
                    app/FileTableModel.cpp
                    app/UiFormat.h
                    app/Elevation.h
                    app/Elevation.cpp
                )
                set_target_properties(FolderScannerUiTests PROPERTIES AUTOMOC ON)
                target_include_directories(FolderScannerUiTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app")
                target_link_libraries(FolderScannerUiTests PRIVATE Qt6::Widgets Qt6::Test FolderScanner shell32 advapi32)
                folder_scanner_apply_project_settings(FolderScannerUiTests)
                folder_scanner_map_prefix(FolderScannerUiTests "${FOLDER_SCANNER_QT_PREFIX}" "Qt")
                add_test(NAME ui_model COMMAND FolderScannerUiTests)
            endif()
        endif()
    else()
        message(STATUS "Qt6 Widgets not found; FolderScannerUi will not be built. "
                       "Pass -DCMAKE_PREFIX_PATH=<Qt>/6.8.3/mingw_64 to enable it.")
    endif()
endif()