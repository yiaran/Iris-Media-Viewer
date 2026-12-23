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
