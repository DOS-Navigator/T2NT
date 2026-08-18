// t2nt - TASM to NASM transpiler
// Shared types: tokens, IR, symbol table.
//
// Target dialect: 16-bit TASM/MASM (MASM mode), as used by DOS Navigator.
// Output dialect: NASM, primarily -f obj (16-bit OMF) and -f bin.

#ifndef T2NT_H
#define T2NT_H

#include <string>
#include <vector>
#include <map>
#include <set>
#include <memory>

namespace t2nt {

// ---------------------------------------------------------------- tokens

enum class Tok {
    End,        // end of line
    Ident,      // identifier / keyword
    Number,     // numeric literal (original spelling kept)
    String,     // 'x' or "x"
    Punct,      // , : [ ] ( ) + - * / etc
    Comment,    // ; ...
    Angle       // <...> TASM literal-brackets argument
};

struct Token {
    Tok         kind = Tok::End;
    std::string text;   // spelling as written
    int         col  = 0;

    bool is(const char* s) const;          // case-insensitive compare
    bool isPunct(const char* s) const;
};

// A physical source line split into tokens (comment separated out).
struct Line {
    int                 no = 0;
    std::string         raw;
    std::vector<Token>  toks;
    std::string         comment;    // trailing ; comment, without the ';'
    bool                blank = false;
};

// ---------------------------------------------------------------- IR

enum class Op {
    Blank,          // empty / comment-only line
    CpuDirective,   // .386 .486p .187 ...
    ModelDirective, // .model
    SectionDir,     // .code .data .stack .data?
    SegmentBegin,   // name SEGMENT ...
    SegmentEnd,     // name ENDS
    GroupDir,       // name GROUP a,b
    Assume,         // ASSUME cs:x
    ProcBegin,      // name PROC [NEAR|FAR]
    ProcEnd,        // name ENDP
    Public,         // PUBLIC a,b
    Extern,         // EXTRN a:word
    Equ,            // name EQU value
    Assign,         // name = value
    Label,          // name LABEL type
    LabelOnly,      // name:
    Data,           // [name] DB/DW/DD/DQ/DT values
    StrucBegin,     // name STRUC
    StrucEnd,       // name ENDS  (resolved against open STRUC)
    MacroBegin,     // name MACRO a,b
    MacroEnd,       // ENDM
    IfDir,          // IF/IFDEF/IFNB/IFE ...
    ElseDir,
    EndifDir,
    Org,            // ORG n
    Even,
    Instruction,    // mov ax,bx
    ReptBegin,      // REPT n
    ReptEnd,        // ENDM closing a REPT
    ModeDir,        // IDEAL / MASM / JUMPS / LOCALS / TITLE ... (no NASM analogue)
    End_,           // END [entry]
    Include,        // INCLUDE file
    Raw             // passthrough / untranslated
};

struct Stmt {
    Op                       op = Op::Blank;
    int                      line = 0;
    std::string              label;      // leading name, if any
    std::string              mnemonic;   // directive or instruction keyword
    std::vector<std::string> args;       // rendered operand strings (TASM form)
    std::string              comment;
    std::string              raw;

    // Segment / proc attributes
    std::string  segAlign, segCombine, segClass;
    bool         use16 = true;
    std::string  procDist;                 // NEAR / FAR
    std::vector<std::string> macroParams;  // for MacroBegin
    std::vector<std::string> notes;        // transpiler remarks
};

// ---------------------------------------------------------------- symbols

enum class SymKind { Unknown, Data, Code, Equate, Extern, Struc, MacroName, SegmentName, Register };

struct Symbol {
    std::string name;
    SymKind     kind = SymKind::Unknown;
    std::string sizeHint;   // byte/word/dword...
};

class SymbolTable {
public:
    void add(const std::string& name, SymKind k, const std::string& sizeHint = "");
    const Symbol* find(const std::string& name) const;
    bool isMemory(const std::string& name) const;   // data or extern data
    bool isKnown(const std::string& name) const;
private:
    std::map<std::string, Symbol> syms_;   // key = uppercased name
};

// ---------------------------------------------------------------- helpers

std::string upper(const std::string& s);
std::string lower(const std::string& s);
bool ieq(const std::string& a, const char* b);
std::string trim(const std::string& s);
bool isRegister(const std::string& s);
bool isSegReg(const std::string& s);
bool isSizeKeyword(const std::string& s);
bool isInstruction(const std::string& s);

// ---------------------------------------------------------------- stages

std::vector<Line> lex(const std::string& src);
std::vector<Token> lexText(const std::string& s);          // tokenize one fragment
std::string        renderTokens(const std::vector<Token>& t, size_t from = 0,
                                size_t to = (size_t)-1);   // tokens -> source text
std::vector<Stmt> parse(const std::vector<Line>& lines, SymbolTable& syms,
                        std::vector<std::string>& diags);
std::string       generateNasm(const std::vector<Stmt>& prog, const SymbolTable& syms,
                               const std::string& srcName,
                               std::vector<std::string>& diags);

} // namespace t2nt

#endif
