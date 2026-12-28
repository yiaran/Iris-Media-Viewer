# Built on demand, excluded from normal builds and portable releases.
add_executable(iris_viewer_bench EXCLUDE_FROM_ALL benchmark_viewer.cpp ../resources/iris.qrc)
target_link_libraries(iris_viewer_bench PRIVATE iris_ui)
if(MSVC)
    target_link_options(iris_viewer_bench PRIVATE $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>)
endif()

add_executable(iris_tests
    test_core_and_image.cpp
)

target_link_libraries(iris_tests PRIVATE
    iris_core
    Qt6::Test
)

if(MSVC)
    target_link_options(iris_tests PRIVATE
        $<$<CONFIG:Release>:/LTCG>
    )
endif()

add_test(NAME iris_core_and_image_tests COMMAND iris_tests)

add_executable(iris_ui_tests test_ui.cpp ../resources/iris.qrc)
target_link_libraries(iris_ui_tests PRIVATE iris_ui Qt6::Test)
if(MSVC)
    target_link_options(iris_ui_tests PRIVATE $<$<CONFIG:Release>:/LTCG>)
endif()
add_test(NAME iris_window_and_playback_tests COMMAND iris_ui_tests)
set_tests_properties(iris_core_and_image_tests iris_window_and_playback_tests PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 90
)

if(WIN32)
    add_executable(iris_uninstaller_tests test_uninstaller.cpp)
    target_link_libraries(iris_uninstaller_tests PRIVATE Qt6::Test)
    target_include_directories(iris_uninstaller_tests PRIVATE ../src)
    target_compile_definitions(iris_uninstaller_tests PRIVATE
        IRIS_UNINSTALLER_PATH="$<TARGET_FILE:IrisUninstaller>")
    if(MSVC)
        target_compile_options(iris_uninstaller_tests PRIVATE /utf-8)
    endif()
    add_dependencies(iris_uninstaller_tests IrisUninstaller)
    add_test(NAME iris_uninstaller_tests COMMAND iris_uninstaller_tests)
    set_tests_properties(iris_uninstaller_tests PROPERTIES TIMEOUT 120)
endif()
