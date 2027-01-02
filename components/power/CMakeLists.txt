cmake_minimum_required(VERSION 3.22)
project(power LANGUAGES CXX)

add_library(power STATIC src/solver.cc)
target_compile_features(power PUBLIC cxx_std_23)
target_include_directories(power PUBLIC include)
target_link_libraries(power PUBLIC components::motor PRIVATE m)

add_library(components::power ALIAS power)
