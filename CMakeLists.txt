cmake_minimum_required(VERSION 3.20)
project(RamTestOpen VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(UNICODE _UNICODE)
if(MSVC)
    add_compile_options(/utf-8 /W3 /EHsc)
endif()

# Core library shared between RamTestOpen and automated tests
add_library(ramtest_core STATIC
    src/privilege_awe.cpp
    src/hw_info.cpp
    src/mem_kernels.cpp
    src/mem_kernels_avx2.cpp
    src/test_engine.cpp
    src/report_html.cpp
)

if(MSVC)
    set_source_files_properties(src/mem_kernels_avx2.cpp PROPERTIES COMPILE_FLAGS "/arch:AVX2")
else()
    set_source_files_properties(src/mem_kernels_avx2.cpp PROPERTIES COMPILE_FLAGS "-mavx2")
endif()

target_include_directories(ramtest_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(ramtest_core PUBLIC advapi32 wevtapi)

add_executable(RamTestOpen WIN32
    src/main.cpp
    src/cli.cpp
    src/gui.cpp
    src/resource.rc
)
target_link_libraries(RamTestOpen PRIVATE ramtest_core user32 gdi32 gdiplus comctl32 shell32)

set_target_properties(RamTestOpen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/dist/$<CONFIG>"
)

enable_testing()
add_executable(ramtest_tests tests/test_main.cpp)
target_link_libraries(ramtest_tests PRIVATE ramtest_core)
set_target_properties(ramtest_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/dist/$<CONFIG>"
)
add_test(NAME ramtest_unit_tests COMMAND ramtest_tests)
