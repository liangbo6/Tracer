add_executable(test_x64 main.cpp tests.cpp)
target_link_libraries(test_x64 PRIVATE vmtracer)
target_compile_features(test_x64 PRIVATE cxx_std_17)
