cmake_minimum_required(VERSION 3.14)
project(tree-sitter-csharp-parser LANGUAGES C)

# Define core parser source file
set(TS_CSHARP_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/src/parser.c")

# Conditionally add scanner.c if it exists in this version of the parser
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/scanner.c")
    list(APPEND TS_CSHARP_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/src/scanner.c")
endif()

# Create static library for the C# parser
add_library(tree-sitter-csharp STATIC ${TS_CSHARP_SRCS})

# The parser is linked statically into dncdbg and dncdbg_unit_tests. Without this macro
# parser.c defines TS_PUBLIC as __declspec(dllexport) on Windows, so link.exe exports
# tree_sitter_c_sharp from the executables and creates <exe>.lib and <exe>.exp next to them.
target_compile_definitions(tree-sitter-csharp PRIVATE TREE_SITTER_HIDE_SYMBOLS)

# Expose parser src directory so main project can find parser.h if needed
target_include_directories(tree-sitter-csharp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# CHANGE HERE: Use PUBLIC instead of PRIVATE so targets linking to tree-sitter-csharp 
# will automatically inherit tree-sitter core include directories.
target_link_libraries(tree-sitter-csharp PUBLIC tree-sitter)

# Enable position independent code for the parser library
set_target_properties(tree-sitter-csharp PROPERTIES POSITION_INDEPENDENT_CODE ON)
