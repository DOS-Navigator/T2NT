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
    src/macro/macro.cpp
    src/parser/parser.cpp
    src/ir/ir.cpp
    src/expr/expr.cpp
    src/codegen/nasmgen.cpp
)

target_include_directories(t2nt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

install(TARGETS t2nt RUNTIME DESTINATION bin)

enable_testing()
add_test(NAME help COMMAND t2nt --help)

# The translation tests need Python and NASM, and for DOS Navigator's modules
# the path of its src/asm directory.
set(T2NT_MODULES "" CACHE PATH "DOS Navigator's src/asm directory, for the tests")
find_package(Python3 COMPONENTS Interpreter)
find_program(NASM_PROGRAM nasm)
if(Python3_FOUND AND NASM_PROGRAM)
    set(T2NT_TEST ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.py $<TARGET_FILE:t2nt>
        --nasm ${NASM_PROGRAM})
    if(T2NT_MODULES)
        list(APPEND T2NT_TEST --modules ${T2NT_MODULES})
    endif()
    add_test(NAME translate COMMAND ${Python3_EXECUTABLE} ${T2NT_TEST})
else()
    message(WARNING "Python 3 or NASM not found: only the --help test will run")
endif()
