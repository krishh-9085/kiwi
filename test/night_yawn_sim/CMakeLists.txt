cmake_minimum_required(VERSION 3.10)
project(night_yawn_sim CXX)
set(CMAKE_CXX_STANDARD 14)

add_executable(night_yawn_sim
    night_yawn_sim.cpp
)

target_include_directories(night_yawn_sim PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src
)

if(MSVC)
    target_compile_options(night_yawn_sim PRIVATE /W3 /O2 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(night_yawn_sim PRIVATE -Wall -Wextra -O2)
endif()
