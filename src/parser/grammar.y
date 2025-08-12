%code requires {
#include <string>
#include <vector>
#include <memory>
#include "parser/ast.h"
}

%{
#include <stdio.h>
#include <iostream>
#include "parser.hpp"

extern int yylex();
void yyerror(const char *s);

StatementList *program_root = nullptr;
%}

%union {
    std::string* sval;
    Statement* statement;
    StatementList* statement_list;
    Operand* operand;
    std::vector<std::unique_ptr<Operand>>* operand_list;
}

/* Token Definitions */
%token <sval> IDENTIFIER
%token <sval> NUMBER
%token <sval> HEX_NUMBER
%token <sval> OPCODE_MOV
%token <sval> REGISTER_AX

%token T_MODEL ".model"
%token T_STACK ".stack"
%token T_DATA ".data"
%token T_CODE ".code"
%token T_PROC "proc"
%token T_ENDP "endp"

%token COMMA ","
%token COLON ":"

/* Type Definitions for Non-terminals */
%type <statement_list> program
%type <statement_list> statement_list
%type <statement> statement
%type <statement> directive
%type <statement> procedure
%type <statement> instruction
%type <statement> label

%type <operand_list> operand_list
%type <operand> operand

%%

/* Grammar Rules */

program:
    statement_list {
        program_root = $1;
    }
    ;

statement_list:
      %empty { $$ = new StatementList(); }
    | statement_list statement {
        if ($2) {
            $1->statements.emplace_back($2);
        }
        $$ = $1;
    }
    ;

statement:
      directive
    | procedure
    | instruction
    | label
    ;

directive:
    T_MODEL IDENTIFIER {
        auto direc = new Directive();
        direc->name = ".model";
        auto op = new Operand();
        op->value = *$2;
        direc->values.emplace_back(op);
        delete $2;
        $$ = direc;
    }
    | T_STACK HEX_NUMBER {
        auto direc = new Directive();
        direc->name = ".stack";
        auto op = new Operand();
        op->value = *$2;
        direc->values.emplace_back(op);
        delete $2;
        $$ = direc;
    }
    | T_DATA {
        auto direc = new Directive();
        direc->name = ".data";
        $$ = direc;
    }
    | T_CODE {
        auto direc = new Directive();
        direc->name = ".code";
        $$ = direc;
    }
    ;

procedure:
    IDENTIFIER T_PROC statement_list IDENTIFIER T_ENDP {
        if (*$1 != *$4) {
            yyerror("Mismatched procedure labels");
        }
        auto proc = new Procedure();
        proc->name = *$1;
        proc->body = $3;
        delete $1;
        delete $4;
        $$ = proc;
    }
    ;

instruction:
    OPCODE_MOV operand_list {
        auto instr = new Instruction();
        instr->opcode = "mov";
        instr->operands = std::move(*$2);
        delete $2;
        $$ = instr;
    }
    ;

label:
    IDENTIFIER COLON {
        auto l = new Label();
        l->name = *$1;
        delete $1;
        $$ = l;
    }
    ;

operand_list:
    operand {
        auto list = new std::vector<std::unique_ptr<Operand>>();
        list->emplace_back($1);
        $$ = list;
    }
    | operand_list COMMA operand {
        $1->emplace_back($3);
        $$ = $1;
    }
    ;

operand:
    REGISTER_AX {
        auto op = new Operand();
        op->value = "ax";
        $$ = op;
    }
    | NUMBER {
        auto op = new Operand();
        op->value = *$1;
        delete $1;
        $$ = op;
    }
    ;

%%

void yyerror(const char *s) {
    fprintf(stderr, "Parse error: %s\n", s);
}
