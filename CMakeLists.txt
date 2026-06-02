cmake_minimum_required(VERSION 3.15)
project(VMTracer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(VMPTRACER_DEBUG "Enable debug counters and statistics output" OFF)
if(VMPTRACER_DEBUG)
    add_compile_definitions(VMPTRACER_DEBUG)
endif()

set(ASMJIT_STATIC ON)
set(ASMJIT_TARGET_TYPE STATIC)
add_subdirectory(third_party/zydis)
add_subdirectory(third_party/asmjit)
add_subdirectory(vmp_tracer)
add_subdirectory(test_x64)
