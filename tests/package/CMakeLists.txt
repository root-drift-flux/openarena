cmake_minimum_required(VERSION 3.16)
project(openarena_consumer LANGUAGES C)

find_package(openarena CONFIG REQUIRED)

add_executable(openarena_c_consumer main.c)
target_compile_features(openarena_c_consumer PRIVATE c_std_11)
target_link_libraries(openarena_c_consumer PRIVATE openarena::openarena)
