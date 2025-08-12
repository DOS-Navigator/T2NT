#ifndef NASMGEN_H
#define NASMGEN_H

#include "parser/ast.h"
#include <iostream>

class CodeGenerator {
public:
    void generate(StatementList *ast, std::ostream &out);

private:
    void generateStatement(Statement *stmt, std::ostream &out, int indent);
    void generateInstruction(Instruction *instr, std::ostream &out, int indent);
    void generateLabel(Label *label, std::ostream &out, int indent);
    void generateDirective(Directive *direc, std::ostream &out, int indent);
    void generateProcedure(Procedure *proc, std::ostream &out, int indent);
};

#endif // NASMGEN_H
