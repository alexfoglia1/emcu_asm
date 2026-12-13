cmake_minimum_required(VERSION 3.21)
project(emcu-asm LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(EMCU_CORE_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../core/src/include"
    CACHE PATH "Directory containing EMCU cpu.h and mem.h")

add_executable(emcu-asm
    src/main.cpp
    src/assembler.cpp
    src/include/assembler.h
)
target_include_directories(emcu-asm PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/include"
    "${EMCU_CORE_INCLUDE_DIR}"
)
