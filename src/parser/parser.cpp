// t2nt parser - recognises TASM statement forms and populates the symbol table.
//
// Assembly statements have a small, fixed set of shapes:
//     [label[:]] [prefix] [directive|instruction] [operands] [; comment]
// so a recursive-descent parser is overkill; what matters is classifying the
// line correctly and recording what every name stands for.

#include "../t2nt.h"

namespace t2nt {

namespace {

bool oneOf(const std::string& s, const char* const* list) {
    for (int i = 0; list[i]; ++i) if (s == list[i]) return true;
    return false;
}

const char* const kModes[] = {
    "IDEAL", "MASM", "MASM51", "NOMASM51", "QUIRKS", "JUMPS", "NOJUMPS", "LOCALS", "NOLOCALS",
    "TITLE", "SUBTTL", "RADIX", "WARN", "NOWARN", "SMART", "NOSMART", "NAME", "PAGE", "PURGE",
    "LIST", "XLIST", "LALL", "SALL", "XALL", "CREF", "XCREF", "LFCOND", "SFCOND", "TFCOND",
    "MULTERRS", "NOMULTERRS", "EMUL", "NOEMUL", "ALPHA", "SEQ", "DOSSEG", "VERSION", nullptr };

const char* const kRefused[] = {
    "RECORD", "UNION", "ENUM", "TABLE", "TBLPTR", "TYPEDEF", "PROCDESC", "PROCTYPE", "METHOD",
    "COMM", "WHILE", "EXITM", "GOTO", "STARTUPCODE", "STARTUP", "EXITCODE", "EXIT", "INVOKE",
    "CATSTR", "SUBSTR", "INSTR", "SIZESTR", "TEXTEQU", "PUBLICDLL", "GLOBAL", "INCLUDE",
    "INCLUDELIB", "IRP", "IRPC", "PUSHCONTEXT", "POPCONTEXT", "ENTERD", "ENTERW", "LEAVED",
    "LEAVEW", "SETFIELD", "GETFIELD", "SETFLAG", "TESTFLAG", "MASKFLAG", "FLIPFLAG",
    "FASTIMUL", "RETCODE", "LOOPD", "LOOPDE", "LOOPDNE", "ERR", "ERR1", "ERR2", "ERRE",
    "ERRNZ", "ERRIF", "ERRIFE", "ERRB", "ERRNB", "ERRDEF", "ERRNDEF", "ERRIFDEF", "ERRIFNDEF",
    "ERRIFB", "ERRIFNB", "ERRIDN", "ERRDIF", "ERRIFIDN", "ERRIFDIF", nullptr };

const char* const kIfs[] = {
    "IF", "IFE", "IFDEF", "IFNDEF", "IFB", "IFNB", "IF1", "IF2", "IFIDN", "IFIDNI", "IFDIF",
    "IFDIFI", nullptr };
const char* const kElses[] = {
    "ELSE", "ELSEIF", "ELSEIFE", "ELSEIFDEF", "ELSEIFNDEF", "ELSEIFB", "ELSEIFNB", "ELSEIFIDN",
    "ELSEIFIDNI", "ELSEIFDIF", "ELSEIFDIFI", nullptr };
const char* const kPrefixes[] = {
    "REP", "REPE", "REPZ", "REPNE", "REPNZ", "LOCK", "SEGCS", "SEGDS", "SEGES", "SEGSS",
    "SEGFS", "SEGGS", nullptr };
const char* const kLanguages[] = {
    "PASCAL", "C", "CPP", "BASIC", "FORTRAN", "PROLOG", "SYSCALL", "STDCALL", "NOLANGUAGE",
    nullptr };

// "name DIRECTIVE ..." forms where name is a definition
const char* const kNamed[] = {
    "SEGMENT", "ENDS", "PROC", "ENDP", "MACRO", "EQU", "LABEL", "STRUC", "STRUCT", "GROUP",
    "RECORD", "UNION", "ENUM", "TYPEDEF", "TEXTEQU", "CATSTR", "SUBSTR", "INSTR", "SIZESTR",
    "PROCDESC", "PROCTYPE", nullptr };

bool isCpu(const std::string& s) {
    static const char* const list[] = {
        "8086", "186", "286", "286N", "286C", "286P", "386", "386N", "386C", "386P", "486",
        "486N", "486C", "486P", "586", "586N", "586C", "586P", "686", "686P", "8087", "287",
        "387", "487", "587", "N87", "NO87", nullptr };
    return oneOf(s, list);
}

class Parser {
public:
    Parser(const std::vector<Line>& l, SymbolTable& s, std::vector<std::string>& d)
        : lines(l), syms(s), diags(d) {}

    std::vector<Stmt> run() {
        for (const Line& L : lines) {
            Stmt s;
            s.line = L.no;
            s.comment = L.comment;
            s.hasComment = L.hasComment;
            s.raw = L.raw;
            s.ideal = ideal;
            s.assume = L.assume;
            if (L.verbatim)          s.op = Op::Verbatim;
            else if (L.toks.empty()) s.op = Op::Blank;
            else                     statement(s, L.toks);
            prog.push_back(s);
        }
        if (!strucs.empty())   diags.push_back("unterminated STRUC: " + strucs.back());
        if (!segments.empty()) diags.push_back("unterminated SEGMENT: " + segments.back());
        syms.ideal = ideal;
        return prog;
    }

private:
    const std::vector<Line>&  lines;
    SymbolTable&              syms;
    std::vector<std::string>& diags;
    std::vector<Stmt>         prog;
    std::vector<std::string>  strucs;       // open STRUC names
    std::vector<std::string>  segments;     // open SEGMENT names
    std::vector<char>         blocks;       // 'M' = MACRO, 'R' = REPT
    std::vector<std::string>  procs;
    std::string               current;      // segment code and data go to
    bool                      ideal = false, cpu386 = false, model = false;

    void refuse(Stmt& s, const std::string& why) {
        s.op = Op::Unsupported;
        s.args.assign(1, why);
    }

    Symbol& define(const std::string& name, SymKind k, int size = 0) {
        return syms.add(name, k, size, current);
    }

    void statement(Stmt& s, std::vector<Token> t) {
        if (t[0].is("__T2NT_REFUSED__")) { refuse(s, t.size() > 1 ? t[1].text : ""); return; }

        // `.386` and `P386`, `.MODEL` and `MODEL` are the same directives
        bool dot = t[0].isPunct(".") && t.size() >= 2;
        if (dot || t[0].isPunct("%")) {
            if (t[0].isPunct("%") && t.size() >= 2 && !dot) {
                // %TITLE, %OUT, %LIST ...: listing controls
                s.op = Op::ModeDir;
                s.mnemonic = "%" + t[1].text;
                s.args = splitArgs(t, 2);
                if (t[1].is("INCLUDE")) refuse(s, "include file not found: " + renderTokens(t, 2));
                return;
            }
            t.erase(t.begin());
        }
        std::string d = upper(t[0].text);
        // `Page db 1` declares a variable, whatever PAGE means elsewhere
        bool named = t.size() >= 2 && (t[1].isPunct(":") || t[1].isPunct("=") ||
                     dataSize(t[1].text) || oneOf(upper(t[1].text), kNamed) ||
                     syms.strucs.count(upper(t[1].text)));
        if (!named || dot) {
            std::string cpu = dot ? d : (d.size() > 1 && d[0] == 'P' ? d.substr(1) : "");
            if (isCpu(cpu)) {
                s.op = Op::CpuDirective;
                s.mnemonic = cpu;
                if (cpu == "8086" || cpu[0] <= '2') cpu386 = false;
                else if (cpu.size() >= 3 && cpu[1] == '8' && cpu[2] == '6') cpu386 = true;
                return;
            }
            if (d == "MODEL") { modelDirective(s, t); return; }
            if (sectionDirective(s, d, t)) return;
            if (oneOf(d, kModes) || d == "%OUT" || d == "DISPLAY") {
                s.op = Op::ModeDir;
                s.mnemonic = d;
                s.args = splitArgs(t, 1);
                if (d == "IDEAL") ideal = true;
                if (d == "MASM")  ideal = false;
                return;
            }
            if (d == "REPT") {
                s.op = Op::ReptBegin;
                s.mnemonic = d;
                s.args = splitArgs(t, 1);
                blocks.push_back('R');
                return;
            }
            if (dot && !oneOf(d, kRefused)) { refuse(s, "directive ." + t[0].text); return; }
        }

        size_t i = takeLabel(s, t);
        bool colon = i >= 2;

        if (i >= t.size()) {                        // "name:" with nothing after
            s.op = Op::LabelOnly;
            codeLabel(s.label);
            return;
        }

        std::string kw = upper(t[i].text);
        if (t[i].kind == Tok::Ident && directive(s, t, i, kw)) {
            if (colon && s.op != Op::Data && s.op != Op::StrucInst && s.op != Op::ReptBegin &&
                s.op != Op::MacroCall && s.op != Op::Unsupported && s.op != Op::Label)
                refuse(s, "label with a colon in front of " + kw);
            return;
        }
        if (t[i].isPunct("=")) {
            s.op = Op::Assign;
            s.args = splitArgs(t, i + 1);
            equate(s.label, renderTokens(t, i + 1));
            return;
        }

        // ---- anything else is an instruction or a macro call
        while (i + 1 < t.size() && oneOf(upper(t[i].text), kPrefixes) && t[i + 1].kind == Tok::Ident)
            s.prefixes.push_back(upper(t[i++].text));
        s.op = Op::Instruction;
        s.mnemonic = t[i].text;
        s.args = splitArgs(t, i + 1);
        if (!s.label.empty()) codeLabel(s.label);
        kw = upper(s.mnemonic);
        const Symbol* m = syms.find(kw);
        if (m && m->kind == SymKind::MacroName) s.op = Op::MacroCall;
        else if (t[i].kind != Tok::Ident) refuse(s, "not a statement: " + renderTokens(t, i));
        else if (!isInstruction(kw) && !oneOf(kw, kPrefixes) && !isNasmReserved(kw))
            refuse(s, "unknown instruction or macro " + s.mnemonic);
    }

    size_t takeLabel(Stmt& s, const std::vector<Token>& t) {
        if (t[0].kind != Tok::Ident || t.size() < 2) return 0;
        if (t[1].isPunct(":") && !isSegReg(t[0].text)) {
            s.label = t[0].text;
            return (t.size() > 2 && t[2].isPunct(":")) ? 3 : 2;
        }
        bool def = t[1].isPunct("=");
        if (t[1].kind == Tok::Ident) {
            std::string u = upper(t[1].text);
            def = oneOf(u, kNamed) || dataSize(u) || syms.strucs.count(u);
            // IDEAL puts the directive first: `PROC Label near`
            if (def && oneOf(upper(t[0].text), kNamed)) def = false;
        }
        if (!def) return 0;
        s.label = t[0].text;
        return 1;
    }

    void codeLabel(const std::string& name) { define(name, SymKind::Code, kNear); }

    void equate(const std::string& name, const std::string& value) {
        Symbol& y = define(name, SymKind::Equate);
        if (y.value.empty()) y.value = value;
        else if (y.value != value) y.conflicting = true;
    }

    // ---- simplified segments

    void modelDirective(Stmt& s, const std::vector<Token>& t) {
        s.op = Op::ModelDirective;
        s.mnemonic = ".MODEL";
        s.args = splitArgs(t, 1);
        model = true;
        for (size_t k = 1; k < t.size(); ++k) {
            std::string u = upper(t[k].text);
            if (oneOf(u, kLanguages)) syms.language = u == "NOLANGUAGE" ? "" : u;
            else if (u == "TINY" || u == "SMALL" || u == "COMPACT" || u == "MEDIUM" ||
                     u == "LARGE" || u == "HUGE" || u == "TCHUGE" || u == "TPASCAL")
                syms.model = u;
            else if (u == "USE32") refuse(s, ".MODEL USE32");
            else if (u == "FLAT")  refuse(s, ".MODEL FLAT (this is a 16-bit translator)");
        }
        if (syms.model == "TPASCAL") syms.language = "PASCAL";
    }

    std::string group(const std::string& seg, bool code) {
        bool grouped = syms.model != "TPASCAL" && (!code || syms.model == "TINY");
        Symbol& y = syms.add(seg, SymKind::SegmentName);
        if (grouped) { y.group = "DGROUP"; syms.add("DGROUP", SymKind::GroupName); }
        return seg;
    }

    bool sectionDirective(Stmt& s, const std::string& d, const std::vector<Token>& t) {
        bool tp = syms.model == "TPASCAL";
        if      (d == "CODE"  || d == "CODESEG")  current = group(tp ? "CODE" : "_TEXT", true);
        else if (d == "DATA"  || d == "DATASEG")  current = group(tp ? "DATA" : "_DATA", false);
        else if (d == "DATA?" || d == "UDATASEG") current = group(tp ? "DATA" : "_BSS", false);
        else if (d == "CONST")                    current = group("CONST", false);
        else if (d == "STACK")                    group("STACK", false);
        else if (d == "FARDATA" || d == "FARDATA?" || d == "UFARDATA") {
            current = d == "FARDATA" ? "FAR_DATA" : "FAR_BSS";
            syms.add(current, SymKind::SegmentName);
        } else return false;
        s.op = Op::SectionDir;
        s.mnemonic = "." + d;
        s.label = d == "STACK" ? "STACK" : current;
        s.args = splitArgs(t, 1);
        if (!model) refuse(s, s.mnemonic + " without .MODEL");
        else if ((d == "CODE" || d == "CODESEG") && !s.args.empty()) refuse(s, ".CODE with a name");
        else if ((d == "CODE" || d == "CODESEG") &&
                 (syms.model == "MEDIUM" || syms.model == "LARGE" || syms.model == "HUGE"))
            diags.push_back("line " + std::to_string(s.line) + ": model " + syms.model +
                            " names its code segment after the module; _TEXT is used");
        return true;
    }

    // ---- directives

    bool directive(Stmt& s, const std::vector<Token>& t, size_t i, const std::string& kw) {
        s.mnemonic = kw;
        // In IDEAL mode the name follows the directive: `PROC name FAR`.
        size_t rest = i + 1;
        auto named = [&]() {
            if (s.label.empty() && rest < t.size() && t[rest].kind == Tok::Ident)
                s.label = t[rest++].text;
        };

        if (kw == "ENDM") {
            s.op = (!blocks.empty() && blocks.back() == 'R') ? Op::ReptEnd : Op::MacroEnd;
            if (!blocks.empty()) blocks.pop_back();
            return true;
        }

        if (kw == "SEGMENT") {
            named();
            s.op = Op::SegmentBegin;
            for (size_t j = rest; j < t.size(); ++j) {
                if (t[j].kind == Tok::String) { s.segClass = decodeString(t[j].text); continue; }
                std::string a = upper(t[j].text);
                if (a == "BYTE" || a == "WORD" || a == "DWORD" || a == "PARA" || a == "PAGE")
                    s.segAlign = a;
                else if (a == "PUBLIC" || a == "PRIVATE" || a == "COMMON" || a == "STACK" ||
                         a == "MEMORY")
                    s.segCombine = a;
                else if (a == "AT") { s.segCombine = "AT"; s.args.assign(1, renderTokens(t, j + 1)); break; }
                else if (a == "USE16" || a == "USE32") s.segUse = a;
                else { refuse(s, "segment attribute " + t[j].text); return true; }
            }
            const Symbol* seen = syms.find(s.label);
            if (!seen && s.segUse.empty() && cpu386 && !model) {
                // TASM's default follows the processor; 32-bit code in a DOS
                // program is nearly always an oversight, so say it
                s.segUse = "USE32";
                diags.push_back("line " + std::to_string(s.line) + ": segment " + s.label +
                                " is USE32, TASM's default after .386");
            }
            syms.add(s.label, SymKind::SegmentName);
            segments.push_back(s.label);
            current = s.label;
            return true;
        }

        if (kw == "ENDS") {
            named();
            if (!strucs.empty() && (s.label.empty() || upper(s.label) == upper(strucs.back()))) {
                s.op = Op::StrucEnd;
                s.label = strucs.back();
                strucs.pop_back();
                return true;
            }
            s.op = Op::SegmentEnd;
            if (!segments.empty()) {
                if (s.label.empty()) s.label = segments.back();
                segments.pop_back();
            }
            current = segments.empty() ? "" : segments.back();
            s.args.assign(1, current);
            return true;
        }

        if (kw == "PROC") {
            named();
            s.op = Op::ProcBegin;
            s.language = syms.language;
            procs.push_back(s.label);
            size_t j = rest;
            for (; j < t.size() && t[j].kind == Tok::Ident; ++j) {
                std::string a = upper(t[j].text);
                if (a == "NEAR" || a == "FAR") s.procDist = a;
                else if (oneOf(a, kLanguages)) s.language = a == "NOLANGUAGE" ? "" : a;
                else if (a == "NORMAL") continue;
                else break;
            }
            if (j < t.size() && t[j].is("USES")) {
                for (++j; j < t.size() && t[j].kind == Tok::Ident; ++j) s.uses.push_back(t[j].text);
                if (j < t.size() && t[j].isPunct(",")) ++j;
            }
            if (j < t.size() && !readVars(s, t, j)) { refuse(s, "PROC with " + renderTokens(t, j)); return true; }
            if (s.procDist.empty())
                s.procDist = (syms.model == "MEDIUM" || syms.model == "LARGE" ||
                              syms.model == "HUGE" || syms.model == "TCHUGE") ? "FAR" : "NEAR";
            define(s.label, SymKind::Code, s.procDist == "FAR" ? kFar : kNear);
            return true;
        }

        if (kw == "ENDP") {
            named();
            s.op = Op::ProcEnd;
            if (!procs.empty()) { s.label = procs.back(); procs.pop_back(); }
            return true;
        }

        if (kw == "USES" && !procs.empty()) {
            s.op = Op::ProcVars;
            for (size_t j = i + 1; j < t.size(); ++j)
                if (t[j].kind == Tok::Ident) s.uses.push_back(t[j].text);
            return true;
        }

        if ((kw == "ARG" || kw == "LOCAL") && !procs.empty() && blocks.empty()) {
            s.op = Op::ProcVars;
            if (!readVars(s, t, i + 1)) refuse(s, kw + " " + renderTokens(t, i + 1));
            return true;
        }

        if (kw == "MACRO") {
            named();
            s.op = Op::MacroBegin;
            s.macroParams = splitArgs(t, rest);
            syms.add(s.label, SymKind::MacroName);
            blocks.push_back('M');
            return true;
        }

        if (kw == "LOCAL" && !blocks.empty()) {
            s.op = Op::MacroLocal;
            s.args = splitArgs(t, i + 1);
            return true;
        }

        if (kw == "STRUC" || kw == "STRUCT") {
            named();
            s.op = Op::StrucBegin;
            if (!strucs.empty() || t.size() > rest) { refuse(s, "nested or derived STRUC"); return true; }
            syms.add(s.label, SymKind::Struc).strucType = upper(s.label);
            syms.strucs[upper(s.label)];
            strucs.push_back(s.label);
            return true;
        }

        if (kw == "EQU") {
            s.op = Op::Equ;
            s.args = splitArgs(t, i + 1);
            if (t.size() == i + 2 && t[i + 1].kind == Tok::Angle) return true;   // text, already applied
            if (t.size() > i + 1 && t[i + 1].is("THIS")) {          // a label by another name
                s.op = Op::Label;
                s.args.assign(1, renderTokens(t, i + 2));
                labelSymbol(s);
                return true;
            }
            equate(s.label, renderTokens(t, i + 1));
            return true;
        }

        if (kw == "LABEL") {
            named();
            s.op = Op::Label;
            s.args = splitArgs(t, rest);
            labelSymbol(s);
            return true;
        }

        if (kw == "PUBLIC") {
            s.op = Op::Public;
            s.args = splitArgs(t, i + 1);
            return true;
        }

        if (kw == "EXTRN" || kw == "EXTERN" || kw == "EXTERNDEF") {
            s.op = Op::Extern;
            s.label = current;
            s.args = splitArgs(t, i + 1);
            for (std::string& a : s.args) {
                std::vector<Token> at = lexText(a);                  // "name : word"
                for (size_t k = 0; k + 1 < at.size(); ++k)           // "C name:word"
                    if (k == 0 && at[1].kind == Tok::Ident && oneOf(upper(at[0].text), kLanguages))
                        at.erase(at.begin());
                if (at.empty()) continue;
                std::string ty = at.size() >= 3 && at[1].isPunct(":") ? upper(at[2].text) : "";
                if (ty == "ABS") { define(at[0].text, SymKind::Equate).value = "0"; refuse(s, "EXTRN " + a); return true; }
                int size = typeSize(ty);
                if (size == kNear || size == kFar) define(at[0].text, SymKind::Code, size);
                else {
                    Symbol& y = define(at[0].text, SymKind::Extern, size);
                    if (syms.strucs.count(ty)) y.strucType = ty;
                }
            }
            return true;
        }

        if (kw == "ASSUME") { s.op = Op::Assume; s.args = splitArgs(t, i + 1); return true; }

        if (kw == "GROUP") {
            named();
            s.op = Op::GroupDir;
            s.args = splitArgs(t, rest);
            syms.add(s.label, SymKind::GroupName);
            for (const std::string& a : s.args)
                syms.add(trim(a), SymKind::SegmentName).group = upper(s.label);
            return true;
        }

        if (kw == "ORG")  { s.op = Op::Org;  s.args = splitArgs(t, i + 1); return true; }
        if (kw == "EVEN" || kw == "ALIGN") {
            s.op = Op::Even;
            s.args = splitArgs(t, i + 1);
            return true;
        }
        if (kw == "END")  { s.op = Op::End_; s.args = splitArgs(t, i + 1); return true; }

        if (oneOf(kw, kIfs))   { s.op = Op::IfDir;   s.args = splitArgs(t, i + 1); return true; }
        if (oneOf(kw, kElses)) { s.op = Op::ElseDir; s.args = splitArgs(t, i + 1); return true; }
        if (kw == "ENDIF")     { s.op = Op::EndifDir; return true; }

        if (int size = dataSize(kw)) {
            s.op = Op::Data;
            s.args = splitArgs(t, i + 1);
            if (!strucs.empty()) {
                Field f;
                f.struc = strucs.back();
                f.name = s.label;
                f.size = size;
                f.mnemonic = kw;
                f.args = s.args;
                syms.strucs[upper(strucs.back())].push_back(f);
                return true;
            }
            if (!s.label.empty()) {
                // `name: db` is a code label that happens to precede data
                if (t[1].isPunct(":")) { codeLabel(s.label); return true; }
                Symbol& y = define(s.label, SymKind::Data, size);
                y.count = dupCount(t, i + 1);
            }
            return true;
        }

        if (syms.strucs.count(kw)) {                                // name EPB <...>
            s.op = Op::StrucInst;
            s.args = splitArgs(t, i + 1);
            if (!strucs.empty()) { refuse(s, "STRUC inside a STRUC"); return true; }
            if (!s.label.empty()) {
                Symbol& y = define(s.label, t[1].isPunct(":") ? SymKind::Code : SymKind::Data);
                y.strucType = kw;
                if (y.kind == SymKind::Code) y.size = kNear;
                else y.count = dupCount(t, i + 1);
            }
            return true;
        }

        if (oneOf(kw, kRefused)) { refuse(s, "directive " + renderTokens(t, i)); return true; }
        s.mnemonic.clear();
        return false;
    }

    static std::string dupCount(const std::vector<Token>& t, size_t from) {
        for (size_t j = from; j < t.size() && !t[j].isPunct(","); ++j)
            if (t[j].is("DUP")) return renderTokens(t, from, j);
        return "";
    }

    void labelSymbol(Stmt& s) {
        std::string ty = s.args.empty() ? "" : upper(trim(s.args[0]));
        int size = typeSize(ty);
        if (size == kNear || size == kFar) define(s.label, SymKind::Code, size);
        else {
            Symbol& y = define(s.label, SymKind::Data, size);
            if (syms.strucs.count(ty)) y.strucType = ty;
            else if (!size) refuse(s, "LABEL of type " + ty);
        }
    }

    // ARG a:word, b:dword:2 = size RETURNS c:word
    static bool readVars(Stmt& s, const std::vector<Token>& t, size_t j) {
        while (j < t.size()) {
            if (t[j].isPunct("=") && j + 1 < t.size()) { s.varSize = t[j + 1].text; j += 2; continue; }
            if (t[j].kind != Tok::Ident || t[j].is("RETURNS")) return false;
            VarDecl v;
            v.name = t[j++].text;
            v.type = "WORD";
            v.count = "1";
            if (j + 1 < t.size() && t[j].isPunct("[")) {             // name[count]
                size_t e = j + 1;
                while (e < t.size() && !t[e].isPunct("]")) ++e;
                v.count = renderTokens(t, j + 1, e);
                j = e + 1;
            }
            if (j + 1 < t.size() && t[j].isPunct(":")) {
                if (t[++j].kind != Tok::Ident) return false;
                v.type = upper(t[j++].text);
                if (v.type == "PTR" || (j < t.size() && t[j].is("PTR"))) return false;
                if (j + 1 < t.size() && t[j].isPunct(":")) { v.count = t[j + 1].text; j += 2; }
            }
            s.vars.push_back(v);
            if (j < t.size() && t[j].isPunct(",")) ++j;
            else if (j < t.size() && !t[j].isPunct("=")) return false;
        }
        return true;
    }
};

} // namespace

std::vector<Stmt> parse(const std::vector<Line>& lines, SymbolTable& syms,
                        std::vector<std::string>& diags) {
    return Parser(lines, syms, diags).run();
}

} // namespace t2nt
