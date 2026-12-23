cmake_minimum_required(VERSION 3.10)
project(touch_gesture_sim CXX)
set(CMAKE_CXX_STANDARD 14)

add_executable(touch_gesture_sim
    touch_gesture_sim.cpp
    ../../src/hardware/touch/TouchGestureLogic.cpp
)

target_include_directories(touch_gesture_sim PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src
)

if(MSVC)
    target_compile_options(touch_gesture_sim PRIVATE /W3 /O2 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(touch_gesture_sim PRIVATE -Wall -Wextra -O2)
endif()
