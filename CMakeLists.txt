cmake_minimum_required(VERSION 3.21)
set(CMAKE_TOOLCHAIN_FILE "C:/Users/alex1/git/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain")
set(VCPKG_TARGET_TRIPLET "x64-windows" CACHE STRING "vcpkg triplet")
project(emcu-asm LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
list(PREPEND CMAKE_PREFIX_PATH "C:/Qt/5.15.2/msvc2019_64/lib/cmake/Qt5")
set(Qt5_DIR "C:/Qt/5.15.2/msvc2019_64/lib/cmake/Qt5" CACHE PATH "Qt package directory")
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

set(Qt5Core_DIR "C:/Qt/5.15.2/msvc2019_64/lib/cmake/Qt5Core" CACHE PATH "Qt component directory")
set(Qt5_DIR "C:/Qt/5.15.2/msvc2019_64/lib/cmake/Qt5" CACHE PATH "Qt package directory")
find_package(Qt5 REQUIRED COMPONENTS Core)

set(SOURCES
    src/main.cpp
    src/assembler.cpp
)

set(HEADERS
    src/include/assembler.h)

add_executable(emcu-asm ${SOURCES} ${HEADERS})
target_include_directories(emcu-asm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/include")
target_include_directories(emcu-asm PRIVATE
    "C:/Users/alex1/git/EasyMCU/src/include"
)
if(WIN32)
    add_custom_command(TARGET emcu-asm POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "C:/Users/alex1/git/EasyMCU/build/$<CONFIG>/EasyMCU.dll" "$<TARGET_FILE_DIR:emcu-asm>"
        VERBATIM)
endif()
target_link_libraries(emcu-asm PRIVATE
    "C:/Users/alex1/git/EasyMCU/build/$<CONFIG>/EasyMCU.lib"
    Qt5::Core
)

