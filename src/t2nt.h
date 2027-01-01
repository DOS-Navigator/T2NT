// t2nt - TASM to NASM transpiler
// Shared types: tokens, IR, symbol table, operand values.
//
// Source dialect: 16-bit TASM, MASM and IDEAL mode, as used by DOS Navigator.
// Output dialect: NASM, -f obj (16-bit OMF) and -f bin.
//
// The stages, in order:
//   loadLines     text -> lines of tokens; INCLUDE, COMMENT blocks, END
//   expandMacros  text equates; macros NASM cannot express are expanded here
//   scopeLocals   LOCALS @@x labels get one unambiguous name each
//   parse         lines -> statements + symbol table
//   generateNasm  statements -> NASM, evaluating operands with TASM's rules
//
// One rule holds throughout: what cannot be translated faithfully must not
// assemble. It becomes a %error line in the output and a diagnostic.

#ifndef T2NT_H
#define T2NT_H

#include <map>
#include <set>
#include <string>
#include <vector>

namespace t2nt {

// ---------------------------------------------------------------- tokens

enum class Tok {
    End,        // end of line
    Ident,      // identifier / keyword
    Number,     // numeric literal (original spelling kept)
    String,     // 'x' or "x", with the quotes, doubled quotes still doubled
    Punct,      // , : [ ] ( ) + - * / etc
    Angle       // <...> TASM literal-brackets argument
};

struct Token {
    Tok         kind = Tok::End;
    std::string text;   // spelling as written
    int         col  = 0;

    bool is(const char* s) const;          // identifier, case-insensitive
    bool isPunct(const char* s) const;
};

// A source line split into tokens (comment separated out).
struct Line {
    int                 no = 0;
    std::string         raw;
    std::vector<Token>  toks;
    std::string         comment;       // trailing ; comment, without the ';'
    bool                hasComment = false;
    bool                verbatim = false;  // emit `raw` as a comment only
    std::string         assume;        // MACRO line: ASSUME state where it is used
};

// ---------------------------------------------------------------- IR

enum class Op {
    Blank,          // empty / comment-only line
    Verbatim,       // source text kept as a comment
    CpuDirective,   // .386 .486p .187 ...
    ModelDirective, // .model
    SectionDir,     // .code .data .stack .data?
    SegmentBegin,   // name SEGMENT ...
    SegmentEnd,     // name ENDS
    GroupDir,       // name GROUP a,b
    Assume,         // ASSUME cs:x
    ProcBegin,      // name PROC [NEAR|FAR]
    ProcEnd,        // name ENDP
    ProcVars,       // ARG / LOCAL / USES inside a PROC
    Public,         // PUBLIC a,b
    Extern,         // EXTRN a:word
    Equ,            // name EQU value
    Assign,         // name = value
    Label,          // name LABEL type
    LabelOnly,      // name:
    Data,           // [name] DB/DW/DD/DQ/DT values
    StrucBegin,     // name STRUC
    StrucEnd,       // name ENDS  (resolved against open STRUC)
    StrucInst,      // [name] STRUCNAME <...>
    MacroBegin,     // name MACRO a,b
    MacroLocal,     // LOCAL a,b inside a macro
    MacroEnd,       // ENDM
    IfDir,          // IF/IFDEF/IFNB/IFE ...
    ElseDir,
    EndifDir,
    Org,            // ORG n
    Even,
    Instruction,    // mov ax,bx
    MacroCall,      // invocation of a macro kept as a NASM macro
    ReptBegin,      // REPT n
    ReptEnd,        // ENDM closing a REPT
    ModeDir,        // IDEAL / MASM / JUMPS / LOCALS / TITLE ...
    End_,           // END [entry]
    Unsupported     // refused: becomes %error
};

// One ARG or LOCAL variable of a PROC.
struct VarDecl {
    std::string name, type, count;
};

struct Stmt {
    Op                       op = Op::Blank;
    int                      line = 0;
    std::string              label;      // leading name, if any
    std::string              mnemonic;   // directive or instruction keyword
    std::vector<std::string> prefixes;   // REP, LOCK, SEGCS ...
    std::vector<std::string> args;       // operands as TASM source text
    std::string              comment;
    bool                     hasComment = false;
    std::string              raw;
    bool                     ideal = false;

    std::string  segAlign, segCombine, segClass, segUse;
    std::string  procDist;                 // NEAR / FAR
    std::string  language;                 // of .MODEL or PROC, upper case
    std::vector<std::string> uses;
    std::vector<VarDecl>     vars;         // ARG or LOCAL
    std::string              varSize;      // ARG a,b = name
    std::vector<std::string> macroParams;
    std::string              assume;
};

// ---------------------------------------------------------------- symbols

enum class SymKind { Unknown, Data, Code, Equate, Extern, Struc, MacroName,
                     SegmentName, GroupName };

// Operand sizes are byte counts; these two stand for code distances.
const int kNear = -1;
const int kFar  = -2;

struct Symbol {
    std::string name;                 // spelling of the definition
    SymKind     kind = SymKind::Unknown;
    int         size = 0;             // bytes, kNear, kFar or 0 = unknown
    std::string strucType;
    std::string segment;              // upper case name of the segment holding it
    std::string group;                // for segments
    std::string count;                // DUP count of the first item, if any
    std::string value;                // equates: the source text
    bool        conflicting = false;  // equate defined twice with other values
    int         defs = 0;
};

struct Field {
    std::string struc, name, strucType;
    int         size = 0;
    std::string mnemonic;
    std::vector<std::string> args;
};

class SymbolTable {
public:
    Symbol& add(const std::string& name, SymKind k, int size = 0,
                const std::string& segment = "");
    const Symbol* find(const std::string& name) const;
    Symbol*       find(const std::string& name);

    std::map<std::string, std::vector<Field>> strucs;       // key = upper name
    std::map<std::string, std::string>        localNames;   // internal -> NASM name
    bool        ideal = false;
    std::string model, language;                            // upper case
private:
    std::map<std::string, Symbol> syms_;                    // key = upper name
};

// ---------------------------------------------------------------- operands

// The value of a TASM expression: a register, a number, an address, or a
// memory reference with its type, segment override and index registers.
struct Val {
    std::string text;                 // number or displacement, as NASM text
    int         prec = 9;             // NASM precedence of `text`
    std::vector<std::string> regs;    // base and index registers
    std::string reg;                  // the operand is this register
    std::string sreg;                 // explicit override: ES:
    std::string frame;                // explicit GROUP: or SEGMENT:
    std::string sym;                  // symbol the address is relative to
    std::string strucType;
    int         size = 0;
    bool        mem = false;          // reads memory
    bool        bracket = false;      // came through [ ]
    bool        isShort = false;
    bool        offset = false;       // OFFSET x
    bool        opaque = false;       // macro parameter
    bool        text_ = false;        // multi-value EQU, usable in data only
    bool        pure() const {        // plain number
        return reg.empty() && regs.empty() && !mem && sym.empty() && sreg.empty();
    }
};

struct EvalCtx {
    const SymbolTable*               syms = nullptr;
    const std::map<std::string, int>* macroParams = nullptr;
    const std::map<std::string, Val>* procVars = nullptr;
};

// Evaluate one operand. On failure `err` says why.
bool evaluate(const std::string& text, const EvalCtx& ctx, Val& out, std::string& err);

std::string nasmName(const SymbolTable& syms, const std::string& name);
std::string decodeString(const std::string& token);        // without quotes
std::string quoteBytes(const std::string& bytes);          // NASM literal(s) for DB

// ---------------------------------------------------------------- helpers

std::string upper(const std::string& s);
std::string lower(const std::string& s);
bool ieq(const std::string& a, const char* b);
std::string trim(const std::string& s);
int  registerSize(const std::string& s);                    // 0 = not a register
bool isRegister(const std::string& s);
bool isSegReg(const std::string& s);
bool isInstruction(const std::string& s);
bool isNasmReserved(const std::string& s);
int  typeSize(const std::string& s);                        // BYTE -> 1, NEAR -> kNear
int  dataSize(const std::string& s);                        // DB -> 1, DW -> 2, 0 = none
bool isLocalName(const std::string& s);                     // name made by scopeLocals

std::vector<Token> lexText(const std::string& s);           // tokenize one fragment
std::string renderTokens(const std::vector<Token>& t, size_t from = 0,
                         size_t to = (size_t)-1);           // tokens -> source text
std::vector<std::string> splitArgs(const std::vector<Token>& t, size_t from = 0);
std::vector<std::string> splitList(const std::string& s);   // top-level commas
std::map<std::string, std::string> parseAssume(const std::vector<std::string>& args,
                                               std::map<std::string, std::string> state);

// ---------------------------------------------------------------- stages

std::vector<Line> loadLines(const std::string& src, const std::string& dir,
                            std::vector<std::string>& diags, int depth = 0);
std::vector<Line> expandMacros(const std::vector<Line>& lines,
                               std::vector<std::string>& diags);
void scopeLocals(std::vector<Line>& lines, SymbolTable& syms,
                 std::vector<std::string>& diags);
std::vector<Stmt> parse(const std::vector<Line>& lines, SymbolTable& syms,
                        std::vector<std::string>& diags);
std::string generateNasm(const std::vector<Stmt>& prog, const SymbolTable& syms,
                         const std::string& srcName, std::vector<std::string>& diags);

} // namespace t2nt

#endif
