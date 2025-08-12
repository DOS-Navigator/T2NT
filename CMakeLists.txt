# Set a modern CMake version to enable robust policies and features.
# This implicitly sets CMP0098 to NEW, ensuring build artifacts are
# generated in the binary directory.
cmake_minimum_required(VERSION 3.17)

project(t2nt CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g")

# Find the required generator tools.
find_package(BISON REQUIRED)
find_package(FLEX REQUIRED)

set(BISON_EXTRA_FLAGS "-Wcounterexamples")

# Define paths for generated files using absolute paths to avoid CWD issues.
set(BISON_OUTPUT_FILE ${CMAKE_CURRENT_BINARY_DIR}/parser.cpp)
set(BISON_HEADER_FILE ${CMAKE_CURRENT_BINARY_DIR}/parser.hpp)
set(FLEX_OUTPUT_FILE ${CMAKE_CURRENT_BINARY_DIR}/scanner.cpp)

#=============================================================================
# BISON (Parser) GENERATION
#=============================================================================
# Step 1: Define the custom command to generate the parser source and header.
add_custom_command(
  OUTPUT  ${BISON_OUTPUT_FILE} ${BISON_HEADER_FILE}
  COMMAND ${BISON_EXECUTABLE}
          --defines=${BISON_HEADER_FILE}
          --output=${BISON_OUTPUT_FILE}
          ${CMAKE_CURRENT_SOURCE_DIR}/src/parser/grammar.y
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/parser/grammar.y
  COMMENT "Generating C++ parser from grammar.y"
  VERBATIM
)

# Step 2: Create a wrapper target to drive the Bison generation.
# This target provides a node in the build graph for other targets to depend on.
add_custom_target(generate_parser ALL
  DEPENDS ${BISON_OUTPUT_FILE} ${BISON_HEADER_FILE}
)

#=============================================================================
# FLEX (Scanner) GENERATION
#=============================================================================
# Step 1: Define the custom command to generate the scanner source.
# Note that this command depends on the Bison-generated header file.
add_custom_command(
  OUTPUT  ${FLEX_OUTPUT_FILE}
  COMMAND ${FLEX_EXECUTABLE}
          --outfile=${FLEX_OUTPUT_FILE}
          ${CMAKE_CURRENT_SOURCE_DIR}/src/lexer/scanner.l
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/lexer/scanner.l ${BISON_HEADER_FILE}
  COMMENT "Generating C++ scanner from scanner.l"
  VERBATIM
)

# Step 2: Create a wrapper target to drive the Flex generation.
add_custom_target(generate_scanner ALL
  DEPENDS ${FLEX_OUTPUT_FILE}
)

#=============================================================================
# MAIN EXECUTABLE TARGET
#=============================================================================
# Define the main executable, including the generated source files.
add_executable(t2nt
  src/main.cpp
  src/parser/ast.cpp
  src/ir/ir.cpp
  src/codegen/nasmgen.cpp
  ${BISON_OUTPUT_FILE}
  ${FLEX_OUTPUT_FILE}
)

# Include the binary directory so the compiler can find the generated header.
target_include_directories(t2nt PRIVATE
  ${CMAKE_CURRENT_BINARY_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Step 3: Establish explicit target-level ordering dependencies.
# This guarantees that the generator targets complete BEFORE any compilation
# for the 't2nt' target begins, preventing race conditions.
add_dependencies(t2nt generate_parser generate_scanner)

# Link against the Flex library if needed (e.g., for yywrap).
target_link_libraries(t2nt PRIVATE ${FLEX_LIBRARIES})
