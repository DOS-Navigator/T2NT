#ifndef AST_H
#define AST_H

#include <string>
#include <vector>
#include <memory>

// Forward declarations
class Instruction;
class Directive;
class Label;

// Base class for all AST nodes
class Node {
public:
    virtual ~Node() = default;
};

// Base class for all statements
class Statement : public Node {};

// Represents a list of statements
class StatementList : public Node {
public:
    std::vector<std::unique_ptr<Statement>> statements;
};

// Represents a procedure
class Procedure : public Statement {
public:
    std::string name;
    StatementList* body;
};

// Represents an operand
class Operand : public Node {
public:
    std::string value;
};

// Represents an instruction like MOV, ADD, etc.
class Instruction : public Statement {
public:
    std::string opcode;
    std::vector<std::unique_ptr<Operand>> operands;
};

// Represents a directive like DB, DW, etc.
class Directive : public Statement {
public:
    std::string name;
    std::vector<std::unique_ptr<Operand>> values;
};

// Represents a label
class Label : public Statement {
public:
    std::string name;
};

#endif // AST_H
