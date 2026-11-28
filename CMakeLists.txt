cmake_minimum_required(VERSION 3.25)
project(Rapt VERSION 1.0.1 LANGUAGES CXX)

include(CTest)

if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    if(MSVC_VERSION GREATER_EQUAL 1952)
        add_compile_options(/std:c++23)
    elseif(MSVC_VERSION GREATER_EQUAL 1944)
        message(STATUS "Using MSVC's C++23 preview mode. MSVC 19.52+ uses /std:c++23.")
        add_compile_options(/std:c++23preview)
    else()
        message(FATAL_ERROR "Rapt requires MSVC 19.52+ or MSVC 19.44+ with C++23 preview support.")
    endif()

    add_compile_options(/W4 /permissive- /utf-8)
else()
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

add_library(rapt_core STATIC src/core.cpp)
target_include_directories(rapt_core PUBLIC include)

if(WIN32)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_SYSTEM_PROCESSOR MATCHES "ARM|arm|aarch64"
       OR (CMAKE_GENERATOR_PLATFORM AND NOT CMAKE_GENERATOR_PLATFORM STREQUAL "x64"))
        message(FATAL_ERROR "Build Rapt for Windows x64.")
    endif()

    add_executable(Rapt WIN32 src/windows.cpp src/input_files.cpp)
    target_compile_definitions(Rapt PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
        _WIN32_WINNT=0x0A00)
    target_link_libraries(Rapt PRIVATE rapt_core comctl32 ole32 shell32 uuid gdi32 user32)
    if(MSVC)
        target_link_options(Rapt PRIVATE
            "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'")
    endif()
endif()

if(BUILD_TESTING)
    add_executable(rapt_tests tests/core_tests.cpp)
    target_link_libraries(rapt_tests PRIVATE rapt_core)
    if(WIN32)
        target_compile_definitions(rapt_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(rapt_tests PRIVATE psapi)
        add_executable(rapt_save_tests tests/input_save_tests.cpp src/input_files.cpp)
        target_include_directories(rapt_save_tests PRIVATE src)
        target_compile_definitions(rapt_save_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(rapt_save_tests PRIVATE rapt_core)
        add_test(NAME rapt_input_save COMMAND rapt_save_tests)
    endif()
    add_test(NAME rapt_core COMMAND rapt_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference/ex.i")
    add_test(NAME rapt_inputs COMMAND rapt_tests --inputs "${CMAKE_CURRENT_SOURCE_DIR}/tests/inputs")
    add_test(NAME rapt_reference COMMAND rapt_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference/ex.i"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference")
endif()
