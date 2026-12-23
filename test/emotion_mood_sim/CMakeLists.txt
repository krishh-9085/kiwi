cmake_minimum_required(VERSION 3.10)
project(emotion_mood_sim CXX)
set(CMAKE_CXX_STANDARD 14)

add_executable(emotion_mood_sim
    emotion_mood_sim.cpp
    ../../src/face/emotions/MoodState.cpp
)

target_include_directories(emotion_mood_sim PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/host_shim
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src
)

if(MSVC)
    target_compile_options(emotion_mood_sim PRIVATE /W3 /O2 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(emotion_mood_sim PRIVATE -Wall -Wextra -O2)
endif()
