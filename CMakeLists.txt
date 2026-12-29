cmake_minimum_required(VERSION 3.24)

project(Iris
    VERSION 1.2.0
    DESCRIPTION "Iris — 轻便高性能图片、视频与音频播放器"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

option(IRIS_BUILD_TESTS "Build Iris automated unit and performance tests" ON)

# Default Qt6 search hint on this machine if user did not specify CMAKE_PREFIX_PATH
if(WIN32 AND NOT CMAKE_PREFIX_PATH AND EXISTS "C:/Qt/6.12.1/msvc2022_64")
    list(APPEND CMAKE_PREFIX_PATH "C:/Qt/6.12.1/msvc2022_64")
endif()

find_package(Qt6 REQUIRED COMPONENTS
    Core
    Gui
    Widgets
    Network
    OpenGL
    OpenGLWidgets
    Concurrent
    Svg
    SvgWidgets
    Multimedia
    MultimediaWidgets
)

if(WIN32)
    # QZipReader is provided by QtCore. No new DLLs or shell utilities in the update path.
    find_package(Qt6 REQUIRED COMPONENTS CorePrivate)
endif()

if(IRIS_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

# Core & Engine library (shared between Iris app and automated tests)
set(IRIS_ENGINE_SOURCES
    src/core/AppVersion.h
    src/core/AppConfig.h
    src/core/AppConfig.cpp
    src/core/StateStore.h
    src/core/StateStore.cpp
    src/core/MediaTypes.h
    src/core/MediaTypes.cpp
    src/core/MediaListModel.h
    src/core/MediaListModel.cpp
    src/core/FolderScanner.h
    src/core/FolderScanner.cpp
    src/core/FileStamp.h
    src/core/FileStamp.cpp
    src/core/FileOperations.h
    src/core/FileOperations.cpp
    src/core/UpdateChecker.h
    src/core/UpdateChecker.cpp
    src/core/WinIntegration.h
    src/core/WinIntegration.cpp

    src/image/ImageMetadata.h
    src/image/ImageMetadata.cpp
    src/image/WicImageDecoder.h
    src/image/WicImageDecoder.cpp
    src/image/AnimationStream.h
    src/image/AnimationStream.cpp
    src/image/ImageLoader.h
    src/image/ImageLoader.cpp
    src/image/ImageCache.h
    src/image/ImageCache.cpp
    src/image/ImageProcessor.h
    src/image/ImageProcessor.cpp
    src/image/EditCommands.h
    src/image/EditCommands.cpp
)

add_library(iris_core STATIC ${IRIS_ENGINE_SOURCES})

target_include_directories(iris_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(iris_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Qt6::Concurrent
    Qt6::Svg
)

if(WIN32)
    target_sources(iris_core PRIVATE src/update/PortableFiles.cpp src/update/UpdatePackage.cpp)
    target_link_libraries(iris_core PRIVATE Qt6::CorePrivate bcrypt version)
    target_link_libraries(iris_core PUBLIC
        dwmapi
        windowscodecs
        ole32
        shell32
        shlwapi
        advapi32
        propsys
    )
    target_compile_definitions(iris_core PUBLIC
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
endif()

if(MSVC)
    target_compile_options(iris_core PUBLIC
        /utf-8
        /permissive-
        /W3
        /MP
        $<$<CONFIG:Release>:/O2 /Oi /GL>
    )
endif()

set(IRIS_UI_SOURCES
    src/image/IImageCanvas.h
    src/image/CanvasInteraction.h
    src/image/CanvasInteraction.cpp
    src/image/CpuImageCanvas.h
    src/image/CpuImageCanvas.cpp
    src/image/GpuImageCanvas.h
    src/image/GpuImageCanvas.cpp
    src/image/ImageViewportWidget.h
    src/image/ImageViewportWidget.cpp

    src/media/IMediaBackend.h
    src/media/QtMediaBackend.h
    src/media/QtMediaBackend.cpp
    src/media/MediaPlayerView.h
    src/media/MediaPlayerView.cpp

    src/ui/ThemeManager.h
    src/ui/ThemeManager.cpp
    src/ui/OverlayHudWidget.h
    src/ui/OverlayHudWidget.cpp
    src/ui/FilmstripWidget.h
    src/ui/FilmstripWidget.cpp
    src/ui/PlaylistPanel.h
    src/ui/PlaylistPanel.cpp
    src/ui/MetadataPanel.h
    src/ui/MetadataPanel.cpp
    src/ui/EditToolbar.h
    src/ui/EditToolbar.cpp
    src/ui/AnimControlBar.h
    src/ui/AnimControlBar.cpp
    src/ui/SettingsDialog.h
    src/ui/SettingsDialog.cpp
    src/ui/UpdateDialog.h
    src/ui/UpdateDialog.cpp
    src/ui/LaunchMetrics.h
    src/ui/LaunchMetrics.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/WarmHostManager.h
    src/ui/WarmHostManager.cpp

)

add_library(iris_ui STATIC ${IRIS_UI_SOURCES})
target_link_libraries(iris_ui PUBLIC
    iris_core
    Qt6::OpenGL
    Qt6::OpenGLWidgets
    Qt6::SvgWidgets
    Qt6::Multimedia
    Qt6::MultimediaWidgets
)

qt_add_executable(IrisHost WIN32 src/main.cpp resources/iris.qrc)
target_link_libraries(IrisHost PRIVATE iris_ui)

if(WIN32)
    target_link_libraries(iris_ui PUBLIC opengl32 psapi)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.rc")
        target_sources(IrisHost PRIVATE resources/app.rc)
    endif()
endif()

if(MSVC)
    target_link_options(IrisHost PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
endif()

set_target_properties(IrisHost PROPERTIES
    OUTPUT_NAME "IrisHost"
    WIN32_EXECUTABLE TRUE
)

# Ultra-thin pure-Win32 launcher (Iris.exe, ~70 KB, static CRT, zero Qt DLL dependencies!)
# Forwards double-clicks to warm IrisHost.exe via Named Pipe in ~1-5 ms, or spawns IrisHost.exe directly
if(WIN32)
    add_executable(Iris WIN32
        src/launcher/main.cpp
        resources/app.rc
        src/core/IrisRegistrySpec.h
    )
    target_include_directories(Iris PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(Iris PRIVATE
        kernel32
        user32
        shell32
    )
    target_compile_definitions(Iris PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
    if(MSVC)
        target_compile_options(Iris PRIVATE
            /utf-8
            /permissive-
            /W3
            $<$<CONFIG:Release>:/O2 /Oi /GL>
        )
        target_link_options(Iris PRIVATE
            $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
        )
        set_target_properties(Iris PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        )
    endif()
    set_target_properties(Iris PROPERTIES
        OUTPUT_NAME "Iris"
        WIN32_EXECUTABLE TRUE
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
endif()

# Standalone pure-Win32 one-click uninstaller (zero Qt/CRT DLL dependencies!)
if(WIN32)
    add_executable(IrisUninstaller WIN32
        src/uninstaller/main.cpp
        src/uninstaller/uninstaller.rc
        src/update/PortableFiles.cpp
        src/update/ApplyUpdate.cpp
        src/core/IrisRegistrySpec.h
    )
    target_include_directories(IrisUninstaller PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(IrisUninstaller PRIVATE
        version
        bcrypt
        comctl32
        dwmapi
        shell32
        advapi32
        ole32
        user32
        gdi32
    )
    target_compile_definitions(IrisUninstaller PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
    if(MSVC)
        target_compile_options(IrisUninstaller PRIVATE
            /utf-8
            /permissive-
            /W3
            $<$<CONFIG:Release>:/O2 /Oi /GL>
        )
        target_link_options(IrisUninstaller PRIVATE
            $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
        )
        set_target_properties(IrisUninstaller PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        )
    endif()
    set_target_properties(IrisUninstaller PROPERTIES
        OUTPUT_NAME "Uninstall"
        WIN32_EXECUTABLE TRUE
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
endif()

if(IRIS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
