# FoxSpeech.exe: the speech generator of the editor's Qwen3-TTS plugin (FoxVulkanPathTracer/Editor/Speech.cpp runs it).
# See README.md. FoxSpeech.vcxproj builds it with the engine's solution.
cmake_minimum_required(VERSION 3.19)
project(FoxSpeech LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_definitions(_CRT_SECURE_NO_WARNINGS GGML_MAX_NAME=128)
if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()

# One program, for any computer with AVX2 (not only the one it is built on)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
set(GGML_AVX2 ON CACHE BOOL "" FORCE)
set(GGML_FMA ON CACHE BOOL "" FORCE)
set(GGML_F16C ON CACHE BOOL "" FORCE)
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
set(GGML_CCACHE OFF CACHE BOOL "" FORCE)
set(GGML_VULKAN ON CACHE BOOL "" FORCE)
set(GGML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GGML_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(ggml EXCLUDE_FROM_ALL)

file(WRITE "${CMAKE_BINARY_DIR}/version.h.new" "#pragma once\n#define QWEN_VERSION \"f7e9ad5 (Fox Engine)\"\n")
configure_file("${CMAKE_BINARY_DIR}/version.h.new" "${CMAKE_BINARY_DIR}/version.h" COPYONLY)

add_executable(FoxSpeech FoxSpeech.cpp src/qwen.cpp src/pipeline-tts.cpp src/pipeline-codec.cpp)
target_compile_definitions(FoxSpeech PRIVATE QWEN_STATIC)
target_include_directories(FoxSpeech PRIVATE src "${CMAKE_BINARY_DIR}")
target_link_libraries(FoxSpeech PRIVATE ggml ggml-base ggml-cpu ggml-vulkan)
