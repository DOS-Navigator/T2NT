cmake_minimum_required(VERSION 3.15)

project(t2nt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /permissive- /EHsc)
    add_definitions(-D_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -pedantic)
endif()

# No Flex/Bison, and no external dependencies of any kind: the scanner and
# parser are hand written so the tool builds natively on Windows with only a
# C++17 compiler (MSVC, MinGW or clang).
add_executable(t2nt
    src/main.cpp
    src/lexer/lexer.cpp
    src/parser/parser.cpp
    src/ir/ir.cpp
    src/codegen/nasmgen.cpp
)

target_include_directories(t2nt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

install(TARGETS t2nt RUNTIME DESTINATION bin)

enable_testing()
add_test(NAME help COMMAND t2nt --help)
