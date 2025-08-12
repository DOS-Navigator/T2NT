#ifndef TOKEN_H
#define TOKEN_H

typedef enum {
    IDENTIFIER,
    NUMBER,
    STRING,
    COLON,
    COMMA,
    PROC,
    ENDP,
    REGISTER,
    SEGREG,
    OPCODE,
    DATATYPE,
    DIRECTIVE,
    CONDITIONAL,
    PTR,
    HEX_NUMBER,
    BINARY_NUMBER,
    MACRO,
    ENDMACRO,
    ASSIGN,
    INCLUDE,
    DEFINE,
    IFDEF,
    ENDIF,
    DOT,
    END
} Token;

#endif // TOKEN_H
