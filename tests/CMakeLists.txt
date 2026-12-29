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

add_executable(iris_state_tests test_state.cpp)
target_link_libraries(iris_state_tests PRIVATE iris_core Qt6::Test)
add_test(NAME iris_state_tests COMMAND iris_state_tests)
set_tests_properties(iris_state_tests PROPERTIES TIMEOUT 60)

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
    add_executable(iris_update_tests test_update.cpp)
    target_link_libraries(iris_update_tests PRIVATE iris_core Qt6::Test)
    add_test(NAME iris_update_tests COMMAND iris_update_tests)
    set_tests_properties(iris_update_tests PROPERTIES TIMEOUT 45)
    add_executable(iris_native_tests EXCLUDE_FROM_ALL test_native.cpp ../resources/iris.qrc)
    target_link_libraries(iris_native_tests PRIVATE iris_ui Qt6::Test)
    add_executable(iris_update_probe EXCLUDE_FROM_ALL update_probe.cpp ../resources/iris.qrc
                   ../tools/upgrade/Bridge.cpp ../src/update/ApplyUpdate.cpp)
    target_compile_definitions(iris_update_probe PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(iris_update_probe PRIVATE iris_ui)
    if(MSVC)
        foreach(testTarget iris_update_probe iris_state_tests iris_update_tests iris_native_tests)
            target_link_options(${testTarget} PRIVATE $<$<CONFIG:Release>:/LTCG>)
        endforeach()
    endif()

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
