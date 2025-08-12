#include <iostream>
#include <fstream>
#include "parser/ast.h"
#include "codegen/nasmgen.h"

// Bison-generated parser function
extern int yyparse();
// The root of the AST, set by the parser
extern StatementList *program_root;
// The input stream for the lexer
extern FILE *yyin;
int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "Usage: t2nt <input.tasm> <output.nasm>" << std::endl;
        return 1;
    }

    const char *input_filename = argv[1];
    const char *output_filename = argv[2];

    // Open the input file for the lexer
    yyin = fopen(input_filename, "r");
    if (!yyin) {
        std::cerr << "Error: could not open input file " << input_filename << std::endl;
        return 1;
    }

    // Parse the input file
    if (yyparse() != 0) {
        std::cerr << "Error: parsing failed" << std::endl;
        return 1;
    }

    // Open the output file
    std::ofstream out_file(output_filename);
    if (!out_file) {
        std::cerr << "Error: could not open output file " << output_filename << std::endl;
        return 1;
    }

    // Generate NASM code
    if (program_root) {
        CodeGenerator generator;
        generator.generate(program_root, out_file);
    }

    out_file << "end main" << std::endl;

    std::cout << "Transpilation successful!" << std::endl;

    return 0;
}
