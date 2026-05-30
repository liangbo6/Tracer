add_library(vmtracer STATIC
    virtual_cpu.cpp
    virtual_memory.cpp
    trace_writer.cpp
    trace_callback.cpp
    trace_buffer.cpp
    decoder.cpp
    jit_compiler.cpp
    execution_engine.cpp
    smc_handler.cpp
    loop_skipper.cpp
    pe_loader.cpp
    native_bridge.cpp
)

target_include_directories(vmtracer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vmtracer PUBLIC
    Zydis::Zydis
    asmjit::asmjit
)
target_compile_features(vmtracer PUBLIC cxx_std_17)
