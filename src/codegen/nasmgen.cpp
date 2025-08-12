#include "codegen/nasmgen.h"
#include <iostream>

void CodeGenerator::generate(StatementList *ast, std::ostream &out) {
    if (!ast) {
        return;
    }

    for (const auto &stmt : ast->statements) {
        generateStatement(stmt.get(), out, 0);
    }
}

void CodeGenerator::generateStatement(Statement *stmt, std::ostream &out, int indent) {
    if (auto instr = dynamic_cast<Instruction*>(stmt)) {
        generateInstruction(instr, out, indent);
    } else if (auto label = dynamic_cast<Label*>(stmt)) {
        generateLabel(label, out, indent);
    } else if (auto direc = dynamic_cast<Directive*>(stmt)) {
        generateDirective(direc, out, indent);
    } else if (auto proc = dynamic_cast<Procedure*>(stmt)) {
        generateProcedure(proc, out, indent);
    }
}

void CodeGenerator::generateInstruction(Instruction *instr, std::ostream &out, int indent) {
    out << std::string(indent, ' ') << instr->opcode;
    bool first = true;
    for (const auto &op : instr->operands) {
        if (!first) {
            out << ",";
        }
        out << " " << op->value;
        first = false;
    }
    out << std::endl;
}

void CodeGenerator::generateProcedure(Procedure *proc, std::ostream &out, int indent) {
    out << std::string(indent, ' ') << proc->name << " proc" << std::endl;
    if (proc->body) {
        for (const auto &stmt : proc->body->statements) {
            generateStatement(stmt.get(), out, indent + 4);
        }
    }
    out << std::string(indent, ' ') << proc->name << " endp" << std::endl;
}

void CodeGenerator::generateLabel(Label *label, std::ostream &out, int indent) {
    out << std::string(indent, ' ') << label->name << ":" << std::endl;
}

void CodeGenerator::generateDirective(Directive *direc, std::ostream &out, int indent) {
    out << std::string(indent, ' ') << direc->name;
    bool first = true;
    for (const auto &val : direc->values) {
        if (!first) {
            out << ",";
        }
        out << " " << val->value;
        first = false;
    }
    out << std::endl;
}
