cmake_minimum_required(VERSION 3.16)
project(openarena_consumer LANGUAGES C CXX)

find_package(openarena 2.0 CONFIG REQUIRED)

add_executable(openarena_c_consumer main.c)
target_compile_features(openarena_c_consumer PRIVATE c_std_11)
target_link_libraries(openarena_c_consumer PRIVATE openarena::openarena)

add_executable(openarena_cpp_consumer main.cpp)
target_compile_features(openarena_cpp_consumer PRIVATE cxx_std_11)
target_link_libraries(openarena_cpp_consumer PRIVATE openarena::openarena)

add_library(openarena_pic_probe SHARED pic_probe.c)
target_compile_features(openarena_pic_probe PRIVATE c_std_11)
target_link_libraries(openarena_pic_probe PRIVATE openarena::openarena)
