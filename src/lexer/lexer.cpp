// t2nt lexer - hand written, line oriented.
//
// Assembly is a line-oriented language, so the scanner works per physical
// line and hands the parser a token vector plus the trailing comment.
// This avoids a Flex dependency and keeps column/comment fidelity, which a
// transpiler (unlike a compiler) has to preserve.

#include "../t2nt.h"
#include <cctype>
#include <algorithm>

namespace t2nt {

std::string upper(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c){ return (char)std::toupper(c); });
    return r;
}

std::string lower(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c){ return (char)std::tolower(c); });
    return r;
}

bool ieq(const std::string& a, const char* b) { return upper(a) == upper(std::string(b)); }

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool Token::is(const char* s) const {
    return (kind == Tok::Ident) && ieq(text, s);
}
bool Token::isPunct(const char* s) const {
    return (kind == Tok::Punct) && text == s;
}

// ------------------------------------------------------------------ tables

static const char* kRegs[] = {
    "AL","AH","BL","BH","CL","CH","DL","DH",
    "AX","BX","CX","DX","SI","DI","BP","SP",
    "EAX","EBX","ECX","EDX","ESI","EDI","EBP","ESP",
    "CR0","CR2","CR3","DR0","DR1","DR2","DR3","DR6","DR7",
    "ST", nullptr
};
static const char* kSegRegs[] = { "CS","DS","ES","SS","FS","GS", nullptr };
static const char* kSizes[]   = { "BYTE","WORD","DWORD","QWORD","TBYTE","FWORD","NEAR","FAR","SHORT", nullptr };

// 16-bit instruction set actually reachable from TASM sources of this era,
// plus the 386/486 additions DOS Navigator uses.
static const char* kInsns[] = {
    "AAA","AAD","AAM","AAS","ADC","ADD","AND","ARPL","BOUND","BSF","BSR","BSWAP",
    "BT","BTC","BTR","BTS","CALL","CBW","CDQ","CLC","CLD","CLI","CLTS","CMC","CMP",
    "CMPS","CMPSB","CMPSW","CMPSD","CMPXCHG","CPUID","CWD","CWDE","DAA","DAS","DEC",
    "DIV","ENTER","HLT","IDIV","IMUL","IN","INC","INS","INSB","INSW","INSD","INT",
    "INTO","INT3","INVD","INVLPG","IRET","IRETD",
    "JA","JAE","JB","JBE","JC","JCXZ","JECXZ","JE","JG","JGE","JL","JLE","JMP","JNA",
    "JNAE","JNB","JNBE","JNC","JNE","JNG","JNGE","JNL","JNLE","JNO","JNP","JNS","JNZ",
    "JO","JP","JPE","JPO","JS","JZ",
    "LAHF","LAR","LDS","LEA","LEAVE","LES","LFS","LGS","LSS","LGDT","LIDT","LLDT",
    "LMSW","LOCK","LODS","LODSB","LODSW","LODSD","LOOP","LOOPE","LOOPNE","LOOPNZ",
    "LOOPZ","LSL","LTR","MOV","MOVS","MOVSB","MOVSW","MOVSD","MOVSX","MOVZX","MUL",
    "NEG","NOP","NOT","OR","OUT","OUTS","OUTSB","OUTSW","OUTSD","POP","POPA","POPAD",
    "POPF","POPFD","PUSH","PUSHA","PUSHAD","PUSHF","PUSHFD","RCL","RCR","RDMSR",
    "REP","REPE","REPNE","REPNZ","REPZ","RET","RETF","RETN","ROL","ROR","RSM","SAHF",
    "SAL","SAR","SBB","SCAS","SCASB","SCASW","SCASD","SETA","SETAE","SETB","SETBE",
    "SETC","SETE","SETG","SETGE","SETL","SETLE","SETNE","SETNZ","SETZ","SGDT","SIDT",
    "SHL","SHLD","SHR","SHRD","SLDT","SMSW","STC","STD","STI","STOS","STOSB","STOSW",
    "STOSD","STR","SUB","TEST","VERR","VERW","WAIT","WBINVD","WRMSR","XADD","XCHG",
    "XLAT","XLATB","XOR",
    // x87
    "F2XM1","FABS","FADD","FADDP","FBLD","FBSTP","FCHS","FCLEX","FCOM","FCOMP",
    "FCOMPP","FCOS","FDECSTP","FDIV","FDIVP","FDIVR","FDIVRP","FFREE","FIADD",
    "FICOM","FICOMP","FIDIV","FIDIVR","FILD","FIMUL","FINCSTP","FINIT","FIST",
    "FISTP","FISUB","FISUBR","FLD","FLD1","FLDCW","FLDENV","FLDL2E","FLDL2T",
    "FLDLG2","FLDLN2","FLDPI","FLDZ","FMUL","FMULP","FNCLEX","FNINIT","FNOP",
    "FNSAVE","FNSTCW","FNSTENV","FNSTSW","FPATAN","FPREM","FPTAN","FRNDINT",
    "FRSTOR","FSAVE","FSCALE","FSIN","FSINCOS","FSQRT","FST","FSTCW","FSTENV",
    "FSTP","FSTSW","FSUB","FSUBP","FSUBR","FSUBRP","FTST","FUCOM","FUCOMP",
    "FUCOMPP","FWAIT","FXAM","FXCH","FXTRACT","FYL2X","FYL2XP1",
    nullptr
};

static bool inList(const char* const* list, const std::string& s) {
    std::string u = upper(s);
    for (int i = 0; list[i]; ++i) if (u == list[i]) return true;
    return false;
}

bool isRegister(const std::string& s)     { return inList(kRegs, s) || inList(kSegRegs, s); }
bool isSegReg(const std::string& s)       { return inList(kSegRegs, s); }
bool isSizeKeyword(const std::string& s)  { return inList(kSizes, s); }
bool isInstruction(const std::string& s)  { return inList(kInsns, s); }

// ------------------------------------------------------------------ scanner

static bool identStart(char c) {
    return std::isalpha((unsigned char)c) || c == '_' || c == '@' || c == '$' || c == '?';
}
static bool identCont(char c) {
    return std::isalnum((unsigned char)c) || c == '_' || c == '@' || c == '$' || c == '?';
}

static void lexLine(Line& L) {
    const std::string& s = L.raw;
    size_t i = 0, n = s.size();

    while (i < n) {
        char c = s[i];

        if (c == ' ' || c == '\t' || c == '\r') { ++i; continue; }

        // comment runs to end of line
        if (c == ';') {
            L.comment = s.substr(i + 1);
            // strip trailing CR
            while (!L.comment.empty() &&
                   (L.comment.back() == '\r' || L.comment.back() == '\n'))
                L.comment.pop_back();
            break;
        }

        Token t;
        t.col = (int)i;

        // TASM <literal text> argument (used by IFNB <x>, macro calls)
        if (c == '<') {
            size_t j = i + 1;
            int depth = 1;
            std::string inner;
            while (j < n && depth > 0) {
                if (s[j] == '<') ++depth;
                else if (s[j] == '>') { if (--depth == 0) break; }
                inner += s[j];
                ++j;
            }
            t.kind = Tok::Angle;
            t.text = inner;
            L.toks.push_back(t);
            i = (j < n) ? j + 1 : n;
            continue;
        }

        if (c == '\'' || c == '"') {
            char q = c;
            size_t j = i + 1;
            std::string lit(1, q);
            while (j < n) {
                lit += s[j];
                if (s[j] == q) { ++j; break; }
                ++j;
            }
            t.kind = Tok::String;
            t.text = lit;
            L.toks.push_back(t);
            i = j;
            continue;
        }

        if (std::isdigit((unsigned char)c)) {
            size_t j = i;
            while (j < n && (std::isalnum((unsigned char)s[j]) || s[j] == '.')) ++j;
            t.kind = Tok::Number;
            t.text = s.substr(i, j - i);
            L.toks.push_back(t);
            i = j;
            continue;
        }

        if (identStart(c)) {
            size_t j = i;
            while (j < n && identCont(s[j])) ++j;
            t.kind = Tok::Ident;
            t.text = s.substr(i, j - i);
            L.toks.push_back(t);
            i = j;
            continue;
        }

        // punctuation (single char; ':' handled by parser)
        t.kind = Tok::Punct;
        t.text = std::string(1, c);
        L.toks.push_back(t);
        ++i;
    }

    L.blank = L.toks.empty();
}

std::vector<Token> lexText(const std::string& s) {
    Line L;
    L.raw = s;
    lexLine(L);
    return L.toks;
}

// Re-emit tokens as source text. A space is inserted only between two
// word-like tokens, so `byte ptr [bx]` keeps its shape while `[bx+si]`
// does not gain stray spaces.
std::string renderTokens(const std::vector<Token>& t, size_t from, size_t to) {
    if (to > t.size()) to = t.size();
    std::string out;
    auto wordLike = [](const Token& x) {
        return x.kind == Tok::Ident || x.kind == Tok::Number || x.kind == Tok::String;
    };
    for (size_t i = from; i < to; ++i) {
        if (!out.empty()) {
            const Token& prev = t[i - 1];
            if (wordLike(prev) && wordLike(t[i])) out += ' ';
        }
        if (t[i].kind == Tok::Angle) out += "<" + t[i].text + ">";
        else                          out += t[i].text;
    }
    return out;
}

std::vector<Line> lex(const std::string& src) {
    std::vector<Line> out;
    std::string cur;
    int no = 1;

    for (size_t i = 0; i <= src.size(); ++i) {
        if (i == src.size() || src[i] == '\n') {
            Line L;
            L.no  = no++;
            L.raw = cur;
            // strip a trailing CR from CRLF files
            if (!L.raw.empty() && L.raw.back() == '\r') L.raw.pop_back();
            lexLine(L);
            out.push_back(L);
            cur.clear();
            if (i == src.size()) break;
        } else {
            cur += src[i];
        }
    }
    return out;
}

} // namespace t2nt
