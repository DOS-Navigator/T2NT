// t2nt lexer - hand written, line oriented.
//
// Assembly is a line-oriented language, so the scanner works per physical
// line and hands the parser a token vector plus the trailing comment.
// This avoids a Flex dependency and keeps comment fidelity, which a
// transpiler (unlike a compiler) has to preserve.

#include "../t2nt.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace t2nt {

std::string upper(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c){ return c < 128 ? (char)std::toupper(c) : (char)c; });
    return r;
}

std::string lower(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c){ return c < 128 ? (char)std::tolower(c) : (char)c; });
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

typedef std::set<std::string> Names;

static Names words(const char* s) {
    std::istringstream in(s);
    Names out;
    std::string w;
    while (in >> w) out.insert(w);
    return out;
}

int registerSize(const std::string& s) {
    static const Names r8  = words("AL AH BL BH CL CH DL DH");
    static const Names r16 = words("AX BX CX DX SI DI BP SP CS DS ES SS FS GS");
    static const Names r32 = words("EAX EBX ECX EDX ESI EDI EBP ESP CR0 CR2 CR3 CR4 "
                                   "DR0 DR1 DR2 DR3 DR6 DR7 TR3 TR4 TR5 TR6 TR7");
    std::string u = upper(s);
    if (r8.count(u))  return 1;
    if (r16.count(u)) return 2;
    if (r32.count(u)) return 4;
    if (u == "ST")    return 10;
    return 0;
}

bool isRegister(const std::string& s) { return registerSize(s) != 0; }

bool isSegReg(const std::string& s) {
    static const Names r = words("CS DS ES SS FS GS");
    return r.count(upper(s)) != 0;
}

// The instruction set reachable from TASM sources of this era.
bool isInstruction(const std::string& s) {
    static const Names insns = words(
        "AAA AAD AAM AAS ADC ADD AND ARPL BOUND BSF BSR BSWAP BT BTC BTR BTS CALL CBW "
        "CDQ CLC CLD CLI CLTS CMC CMP CMPS CMPSB CMPSW CMPSD CMPXCHG CMPXCHG8B CPUID CWD "
        "CWDE DAA DAS DEC DIV ENTER HLT IDIV IMUL IN INC INS INSB INSW INSD INT INTO INT3 "
        "INVD INVLPG IRET IRETD JA JAE JB JBE JC JCXZ JECXZ JE JG JGE JL JLE JMP JNA JNAE "
        "JNB JNBE JNC JNE JNG JNGE JNL JNLE JNO JNP JNS JNZ JO JP JPE JPO JS JZ LAHF LAR "
        "LDS LEA LEAVE LES LFS LGS LSS LGDT LIDT LLDT LMSW LOCK LODS LODSB LODSW LODSD "
        "LOOP LOOPE LOOPNE LOOPNZ LOOPZ LSL LTR MOV MOVS MOVSB MOVSW MOVSD MOVSX MOVZX "
        "MUL NEG NOP NOT OR OUT OUTS OUTSB OUTSW OUTSD POP POPA POPAD POPF POPFD PUSH "
        "PUSHA PUSHAD PUSHF PUSHFD RCL RCR RDMSR RDTSC REP REPE REPNE REPNZ REPZ RET RETF "
        "RETN ROL ROR RSM SAHF SAL SAR SBB SCAS SCASB SCASW SCASD SETA SETAE SETB SETBE "
        "SETC SETE SETG SETGE SETL SETLE SETNA SETNAE SETNB SETNBE SETNC SETNE SETNG "
        "SETNGE SETNL SETNLE SETNO SETNP SETNS SETNZ SETO SETP SETPE SETPO SETS SETZ SGDT "
        "SIDT SHL SHLD SHR SHRD SLDT SMSW STC STD STI STOS STOSB STOSW STOSD STR SUB TEST "
        "VERR VERW WAIT WBINVD WRMSR XADD XCHG XLAT XLATB XOR "
        "F2XM1 FABS FADD FADDP FBLD FBSTP FCHS FCLEX FCOM FCOMP FCOMPP FCOS FDECSTP FDISI "
        "FDIV FDIVP FDIVR FDIVRP FENI FFREE FIADD FICOM FICOMP FIDIV FIDIVR FILD FIMUL "
        "FINCSTP FINIT FIST FISTP FISUB FISUBR FLD FLD1 FLDCW FLDENV FLDL2E FLDL2T FLDLG2 "
        "FLDLN2 FLDPI FLDZ FMUL FMULP FNCLEX FNDISI FNENI FNINIT FNOP FNSAVE FNSTCW "
        "FNSTENV FNSTSW FPATAN FPREM FPREM1 FPTAN FRNDINT FRSTOR FSAVE FSCALE FSETPM FSIN "
        "FSINCOS FSQRT FST FSTCW FSTENV FSTP FSTSW FSUB FSUBP FSUBR FSUBRP FTST FUCOM "
        "FUCOMP FUCOMPP FWAIT FXAM FXCH FXTRACT FYL2X FYL2XP1");
    return insns.count(upper(s)) != 0;
}

// A TASM name may be a NASM keyword - GETCPU.ASM really does declare
// `CPU PROC NEAR`. NASM's `$` prefix makes it an ordinary identifier.
bool isNasmReserved(const std::string& s) {
    static const Names kw = words(
        "CPU BITS SECTION SEGMENT GROUP ORG ABSOLUTE EXTERN GLOBAL COMMON STATIC REQUIRED "
        "STRUC ENDSTRUC ISTRUC IEND AT TIMES EQU SEG WRT REL ABS DEFAULT FLOAT WARNING "
        "USE16 USE32 USE64 ALIGN ALIGNB SECTALIGN INCBIN DB DW DD DQ DT DO DY DZ RESB RESW "
        "RESD RESQ REST RESO RESY RESZ DUP PTR STRICT NOSPLIT BYTE WORD DWORD QWORD TWORD "
        "OWORD YWORD ZWORD NEAR FAR SHORT TO BND NOBND LIBRARY IMPORT EXPORT UPPERCASE MAP "
        "RAX RBX RCX RDX RSI RDI RBP RSP R8 R9 R10 R11 R12 R13 R14 R15 SIL DIL BPL SPL "
        "ST0 ST1 ST2 ST3 ST4 ST5 ST6 ST7 MM0 MM1 MM2 MM3 MM4 MM5 MM6 MM7 CR8 "
        "SYSCALL SYSENTER SYSEXIT SYSRET PAUSE RDPMC UD0 UD1 UD2 EMMS FEMMS FXSAVE FXRSTOR "
        "FFREEP FCMOVB FCMOVE FCOMI FCOMIP FUCOMI FUCOMIP FISTTP LOADALL LOADALL286 IBTS "
        "XBTS UMOV SMI SMINT ICEBP INT01 INT1 INT03 SALC HINT_NOP0 JRCXZ CQO IRETQ IRETW "
        "RETNW RETFW POPAW POPFW PUSHAW PUSHFW LEAVEW LOOPW ENTERW CRC32 MOVBE POPCNT LZCNT "
        "TZCNT ANDN BEXTR BLSI BLSR BZHI MULX PDEP PEXT RORX SARX SHLX SHRX ADCX ADOX CLAC "
        "STAC CLFLUSH LFENCE MFENCE SFENCE MONITOR MWAIT MOVD MOVQ MOVNTI PREFETCH "
        "PREFETCHW RDRAND RDSEED SWAPGS XGETBV XSETBV XSAVE XRSTOR XBEGIN XEND XTEST XABORT "
        "INVPCID INVEPT INVVPID VMCALL VMXOFF VMXON VMREAD VMWRITE ENDBR32 ENDBR64 "
        "PADDB PADDW PADDD PSUBB PSUBW PSUBD PAND PANDN POR PXOR");
    std::string u = upper(s);
    return kw.count(u) != 0 || isInstruction(u) || isRegister(u);
}

int typeSize(const std::string& s) {
    std::string u = upper(s);
    if (u == "BYTE")  return 1;
    if (u == "WORD")  return 2;
    if (u == "DWORD") return 4;
    if (u == "FWORD" || u == "PWORD") return 6;
    if (u == "QWORD") return 8;
    if (u == "TBYTE") return 10;
    if (u == "NEAR" || u == "PROC") return kNear;
    if (u == "FAR")   return kFar;
    return 0;
}

int dataSize(const std::string& s) {
    std::string u = upper(s);
    if (u == "DB") return 1;
    if (u == "DW") return 2;
    if (u == "DD") return 4;
    if (u == "DF" || u == "DP") return 6;
    if (u == "DQ") return 8;
    if (u == "DT") return 10;
    return 0;
}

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

        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == 26) { ++i; continue; }

        // comment runs to end of line
        if (c == ';') {
            L.hasComment = true;
            L.comment = s.substr(i + 1);
            break;
        }

        Token t;
        t.col = (int)i;

        // TASM <literal text> argument; `!x` inside it stands for x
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

        // a doubled quote inside a string is one quote: 'it''s'
        if (c == '\'' || c == '"') {
            size_t j = i + 1;
            while (j < n) {
                if (s[j] == c) {
                    if (j + 1 < n && s[j + 1] == c) { j += 2; continue; }
                    ++j;
                    break;
                }
                ++j;
            }
            t.kind = Tok::String;
            t.text = s.substr(i, j - i);
            L.toks.push_back(t);
            i = j;
            continue;
        }

        if (std::isdigit((unsigned char)c)) {
            size_t j = i;
            bool point = false;
            while (j < n && (std::isalnum((unsigned char)s[j]) || s[j] == '.')) {
                if (s[j] == '.') point = true;
                ++j;
                // 1.5E+3
                if (point && j < n && (s[j - 1] == 'e' || s[j - 1] == 'E') &&
                    (s[j] == '+' || s[j] == '-')) ++j;
            }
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

        t.kind = Tok::Punct;
        t.text = std::string(1, c);
        L.toks.push_back(t);
        ++i;
    }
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
        if (!out.empty() && wordLike(t[i - 1]) && wordLike(t[i])) out += ' ';
        if (t[i].kind == Tok::Angle) out += "<" + t[i].text + ">";
        else                         out += t[i].text;
    }
    return out;
}

// Split a token range on top-level commas (ignoring commas inside [] or ()).
std::vector<std::string> splitArgs(const std::vector<Token>& t, size_t from) {
    std::vector<std::string> out;
    int depth = 0;
    size_t start = from;
    for (size_t i = from; i <= t.size(); ++i) {
        bool atEnd = (i == t.size());
        if (!atEnd) {
            if (t[i].isPunct("[") || t[i].isPunct("(")) ++depth;
            else if (t[i].isPunct("]") || t[i].isPunct(")")) --depth;
        }
        if (atEnd || (depth == 0 && t[i].isPunct(","))) {
            if (i > start) out.push_back(renderTokens(t, start, i));
            else if (!atEnd || !out.empty()) out.push_back("");
            start = i + 1;
        }
    }
    return out;
}

std::vector<std::string> splitList(const std::string& s) { return splitArgs(lexText(s)); }

// ------------------------------------------------------------------ files

std::vector<Line> loadLines(const std::string& src, const std::string& dir,
                            std::vector<std::string>& diags, int depth) {
    std::vector<Line> out;
    int no = 0;
    bool ended = false;
    std::string commentEnd;       // open COMMENT block: its delimiter

    size_t pos = 0;
    while (pos <= src.size()) {
        size_t nl = src.find('\n', pos);
        if (nl == std::string::npos) nl = src.size();
        Line L;
        L.no  = ++no;
        L.raw = src.substr(pos, nl - pos);
        bool last = (nl == src.size());
        pos = nl + 1;
        if (!L.raw.empty() && L.raw.back() == '\r') L.raw.pop_back();
        if (last && L.raw.empty()) break;

        if (ended || !commentEnd.empty()) {       // after END, or inside COMMENT
            L.verbatim = true;
            if (!commentEnd.empty() && L.raw.find(commentEnd) != std::string::npos)
                commentEnd.clear();
            out.push_back(L);
            continue;
        }

        lexLine(L);

        // a trailing backslash continues the statement on the next line
        while (!L.toks.empty() && L.toks.back().isPunct("\\") && pos <= src.size()) {
            nl = src.find('\n', pos);
            if (nl == std::string::npos) nl = src.size();
            std::string more = src.substr(pos, nl - pos);
            if (!more.empty() && more.back() == '\r') more.pop_back();
            pos = nl + 1;
            ++no;
            std::string joined = L.raw.substr(0, (size_t)L.toks.back().col) + " " + more;
            int first = L.no;
            L = Line();
            L.no = first;
            L.raw = joined;
            lexLine(L);
        }

        if (!L.toks.empty() && L.toks[0].is("COMMENT")) {
            size_t p = L.raw.find_first_not_of(" \t", (size_t)L.toks[0].col + 7);
            if (p != std::string::npos) {
                std::string d(1, L.raw[p]);
                if (L.raw.find(d, p + 1) == std::string::npos) commentEnd = d;
                L.verbatim = true;
            }
        }

        // INCLUDE is read here: without its symbols the operands that use
        // them could not be translated.
        size_t inc = (L.toks.size() > 1 && L.toks[0].isPunct("%")) ? 1 : 0;
        if (!L.verbatim && L.toks.size() > inc + 1 && L.toks[inc].is("INCLUDE")) {
            std::string name = trim(L.raw.substr((size_t)L.toks[inc].col + 7));
            size_t semi = name.find(';');
            if (semi != std::string::npos) name = trim(name.substr(0, semi));
            if (name.size() > 1 && (name[0] == '"' || name[0] == '\'' || name[0] == '<'))
                name = name.substr(1, name.size() - 2);
            for (char& c : name) if (c == '\\') c = '/';
            std::string path = (std::filesystem::path(dir) / name).string();
            std::ifstream f(path, std::ios::binary);
            if (f && depth < 16) {
                std::ostringstream ss;
                ss << f.rdbuf();
                L.verbatim = true;
                out.push_back(L);
                std::string sub = std::filesystem::path(path).parent_path().string();
                for (Line& x : loadLines(ss.str(), sub, diags, depth + 1)) {
                    x.no = L.no;
                    out.push_back(x);
                }
                continue;
            }
            // left for the parser, which refuses it
        }

        if (!L.verbatim && !L.toks.empty() && L.toks[0].is("END")) ended = true;
        out.push_back(L);
    }
    return out;
}

} // namespace t2nt
