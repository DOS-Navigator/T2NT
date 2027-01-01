// t2nt code generator - emits NASM from the parsed statements.
//
// What TASM knows and NASM has to be told, in rough order of how often it bites:
//
//   1. `mov ax,var` reads memory            -> mov ax,[var]
//   2. `inc var`, `mov var,1` take the size of var -> inc word [var]
//   3. ASSUME picks the segment register    -> mov ax,[cs:var]
//   4. `call dwordvar` is a far call        -> call far [dwordvar]
//   5. `ret` in a FAR procedure             -> retf
//   6. ARG / LOCAL / USES write code        -> the prologue and epilogue
//   7. 'AB' is 4142h, `dd label` is a far pointer
//
// What cannot be carried over becomes a %error line, so that NASM stops
// instead of assembling something else.

#include "../t2nt.h"
#include <cctype>
#include <sstream>

namespace t2nt {

namespace {

bool in(const std::string& s, const char* list) {        // " A B C "
    return std::string(list).find(" " + s + " ") != std::string::npos;
}

const char kBranches[] = " CALL JMP JA JAE JB JBE JC JCXZ JECXZ JE JG JGE JL JLE JNA JNAE JNB "
    "JNBE JNC JNE JNG JNGE JNL JNLE JNO JNP JNS JNZ JO JP JPE JPO JS JZ LOOP LOOPE LOOPNE "
    "LOOPNZ LOOPZ ";
const char kStrings[] = " MOVS LODS STOS SCAS CMPS INS OUTS ";
const char kShifts[]  = " SHL SHR SAL SAR ROL ROR RCL RCR ";
// the operand size is fixed or implied, and NASM rejects or ignores one
const char kNoSize[]  = " LEA LES LDS LFS LGS LSS LGDT LIDT SGDT SIDT BOUND INVLPG CMPXCHG8B "
    "FLDENV FSTENV FNSTENV FSAVE FNSAVE FRSTOR ";
// a register operand says nothing about the size of the memory operand
const char kMixed[]   = " MOVZX MOVSX LAR LSL ";

typedef std::map<std::string, std::string> Assume;

struct Proc {
    std::string name, dist, language;
    std::vector<std::string> uses;
    std::map<std::string, Val> vars;
    int  args = 0, locals = 0;             // bytes
    bool framed = false;                   // BP is ours
    bool started = false;                  // prologue written
};

class Gen {
public:
    Gen(const std::vector<Stmt>& p, const SymbolTable& s, std::vector<std::string>& d)
        : prog(p), syms(s), diags(d) {}

    std::string run(const std::string& srcName);

private:
    const std::vector<Stmt>&  prog;
    SymbolTable               syms;
    std::vector<std::string>& diags;
    std::ostringstream        o;

    Assume                    assume, savedAssume;
    bool                      assumeKnown = true;
    std::vector<Proc>         procs;
    std::map<std::string, int> macroParams;
    std::vector<std::string>  macroLocals;
    bool                      inMacro = false, inStruc = false, wait87 = true, use32 = false;
    std::string               segment;                // current, upper case
    std::string               entry;
    std::set<std::string>     opened, early, preproc, dirty, use32Segs, orgSegs;
    const Stmt*               cur = nullptr;

    // ---------------------------------------------------------------- output

    static std::string safe(const std::string& c) {        // NASM joins lines on a final backslash
        return (!c.empty() && c.back() == '\\') ? c + " " : c;
    }

    void line(const std::string& s) {
        o << s;
        if (cur && cur->hasComment && !commentDone) { o << "    ;" << safe(cur->comment); commentDone = true; }
        o << "\n";
    }
    bool commentDone = false;

    void note(const std::string& s) { line("; [t2nt] " + s); }
    void code(const std::string& s) { line("    " + s); touch(); }
    // the segment now holds something; a macro definition does not count
    void touch() { if (!inMacro) dirty.insert(segment); }

    void refuse(const std::string& why) {
        std::string w = why;
        for (char& c : w) if (c == '"') c = '\'';
        line("%error \"t2nt: line " + std::to_string(cur->line) + ": " + w + "\"    ; " +
             safe(trim(cur->raw)));
        diags.push_back("line " + std::to_string(cur->line) + ": not translated: " + why);
    }

    std::string nm(const std::string& s) const { return nasmName(syms, s); }

    // where END says the program starts; only the object format records it
    void entryPoint(const std::string& name) {
        if (!entry.empty() && upper(name) == entry)
            o << "%ifidn __OUTPUT_FORMAT__,obj\n..start:\n%endif\n";
    }

    void label(const std::string& name) {
        entryPoint(name);
        line(nm(name) + ":");
        touch();
    }

    EvalCtx ctx() const {
        EvalCtx c;
        c.syms = &syms;
        c.macroParams = inMacro ? &macroParams : nullptr;
        c.procVars = procs.empty() ? nullptr : &procs.back().vars;
        return c;
    }

    bool eval(const std::string& s, Val& v) {
        std::string err;
        if (evaluate(s, ctx(), v, err)) return true;
        refuse(trim(s) + ": " + err);
        return false;
    }

    // A number NASM can use in %rep, %if, times, align ...
    bool number(const std::string& s, std::string& out) {
        Val v;
        if (!eval(s, v)) return false;
        if (!v.reg.empty() || !v.regs.empty() || v.text_) { refuse(s + " is not a number"); return false; }
        out = v.text;
        return true;
    }

    static std::string grouped(const std::string& s) {
        for (char c : s)
            if (!std::isalnum((unsigned char)c) && c != '_' && c != '%' && c != '$' && c != '.' && c != '@')
                return "(" + s + ")";
        return s;
    }

    // ---------------------------------------------------------------- operands

    void modelAssume() {
        std::string dg = "DGROUP";
        if (syms.model == "TINY")         assume = { {"CS",dg}, {"DS",dg}, {"ES",dg}, {"SS",dg} };
        else if (syms.model == "TPASCAL") assume = { {"CS","CODE"}, {"DS","DATA"} };
        else                              assume = { {"CS","_TEXT"}, {"DS",dg}, {"SS",dg} };
    }

    void parseState(const std::string& s) {
        std::istringstream i(s);
        std::string item;
        assume.clear();
        Assume given;
        while (std::getline(i, item, ';')) {
            size_t eq = item.find('=');
            if (item.compare(0, eq, "MODEL") == 0) modelAssume();
            else given[item.substr(0, eq)] = item.substr(eq + 1);
        }
        for (auto& g : given) assume[g.first] = g.second;
    }

    // The segment register the assembler would have to prefix, or "".
    bool segmentPrefix(const Val& v, std::string& out) {
        std::string def = "ds";
        for (const std::string& r : v.regs) {
            if (r == "bp" || r == "ebp" || r == "esp") def = "ss";
            if (registerSize(r) == 4) break;                  // 32-bit: the first is the base
        }
        out.clear();
        if (!v.sreg.empty()) { if (v.sreg != def) out = v.sreg; return true; }
        if (v.sym.empty() || !assumeKnown) return true;

        std::string seg = v.frame, grp;
        if (seg.empty()) {
            const Symbol* s = syms.find(v.sym);
            seg = v.sym == "$" ? segment : (s ? s->segment : "");
            const Symbol* g = syms.find(seg);
            if (g) grp = g->group;
        }
        if (seg.empty()) return true;                          // EXTRN outside any segment
        auto reaches = [&](const std::string& reg) {
            auto a = assume.find(upper(reg));
            return a != assume.end() && (a->second == seg || (!grp.empty() && a->second == grp));
        };
        if (reaches(def)) return true;
        for (const char* r : { "ds", "ss", "es", "fs", "gs", "cs" })
            if (reaches(r)) { out = r; return true; }
        refuse("no ASSUME reaches " + nm(v.sym) + " in segment " + seg);
        return false;
    }

    static std::string address(const Val& v) {
        std::string regs;
        for (const std::string& r : v.regs) regs += (regs.empty() ? "" : "+") + r;
        std::string t = v.prec < 5 && !v.text.empty() ? "(" + v.text + ")" : v.text;
        if (regs.empty()) return t.empty() ? "0" : t;
        if (t.empty()) return regs;
        if (!v.sym.empty()) return t + "+" + regs;
        return regs + (t[0] == '-' ? "" : "+") + t;
    }

    static std::string sizeWord(int size) {
        switch (size) {
        case 1:  return "byte ";
        case 2:  return "word ";
        case 4:  return "dword ";
        case 8:  return "qword ";
        case 10: return "tword ";
        default: return "";
        }
    }

    // OFFSET GROUP:x - NASM's default frame is the group if there is one.
    std::string framed(const Val& v) const {
        if (v.frame.empty() || v.sym.empty()) return v.text;
        const Symbol* s = syms.find(v.sym);
        const Symbol* g = s ? syms.find(s->segment) : nullptr;
        std::string def = g && !g->group.empty() ? g->group : (s ? s->segment : "");
        return v.frame == def ? v.text : v.text + " wrt " + nm(v.frame);
    }

    // Settle what a bracketed number means; MASM mode leaves it open.
    bool settle(Val& v, const std::string& src) {
        if (v.text_) { refuse("a list as an operand"); return false; }
        if (v.bracket && !v.mem && v.reg.empty()) {
            if (!cur->ideal) {
                refuse(trim(src) + " without a segment is a number to some assemblers and memory "
                       "to others; write ds:" + trim(src));
                return false;
            }
            v.mem = true;
        }
        return true;
    }

    // ---------------------------------------------------------------- procedures

    bool declare(const std::vector<VarDecl>& vars, bool args, const std::string& sizeName) {
        Proc& p = procs.back();
        bool reversed = args && in(p.language, " PASCAL BASIC FORTRAN ");
        int base = args ? (p.dist == "FAR" ? 6 : 4) : 0, total = 0;
        struct Slot { std::string name, struc; int size, bytes; };
        std::vector<Slot> slots;
        for (const VarDecl& d : vars) {
            int size = typeSize(d.type);
            if (size <= 0) { refuse("type " + d.type + " of " + d.name); return false; }
            int count = 0;
            for (char c : d.count) {
                if (!std::isdigit((unsigned char)c)) { refuse("count " + d.count + " of " + d.name); return false; }
                count = count * 10 + (c - '0');
            }
            int bytes = size * count;
            slots.push_back({ d.name, "", size, bytes + (bytes & 1) });   // the stack moves in words
            total += slots.back().bytes;
        }
        int at = args ? base : -p.locals;
        size_t n = slots.size();
        for (size_t k = 0; k < n; ++k) {
            const Slot& s = slots[reversed ? n - 1 - k : k];
            if (!args) at -= s.bytes;
            Val v;
            v.regs.push_back("bp");
            v.text = std::to_string(at);
            v.prec = at < 0 ? 7 : 9;
            v.size = s.size;
            v.mem = true;
            p.vars[upper(s.name)] = v;
            note(s.name + " = " + sizeWord(s.size) + "[" + address(v) + "]");
            if (args) at += s.bytes;
        }
        (args ? p.args : p.locals) += total;
        if (!sizeName.empty()) line("%assign " + nm(sizeName) + " " + std::to_string(total));
        return true;
    }

    // ARG and LOCAL only name stack slots unless a language is in force;
    // then TASM also writes the code that sets them up.
    void prologue() {
        if (procs.empty() || procs.back().started) return;
        Proc& p = procs.back();
        p.started = true;
        if (p.language.empty()) {
            if (!p.uses.empty()) refuse("USES without a language");
            return;
        }
        p.framed = p.args || p.locals;
        if (!p.framed && p.uses.empty()) return;
        bool keep = commentDone;
        commentDone = true;
        note("prologue of " + p.name);
        if (p.framed) { code("push bp"); code("mov bp,sp"); }
        if (p.locals) code("sub sp," + std::to_string(p.locals));
        for (const std::string& r : p.uses) code("push " + lower(r));
        commentDone = keep;
    }

    void ret(const Stmt& s) {
        const Proc* p = procs.empty() ? nullptr : &procs.back();
        bool far = p && p->dist == "FAR";
        std::string m = far ? "retf" : "ret";
        bool writes = p && !p->language.empty() && (p->framed || !p->uses.empty());
        if (!s.args.empty()) {
            std::string n;
            if (writes) { refuse("RET with a number in a procedure with ARG, LOCAL or USES"); return; }
            if (number(s.args[0], n)) code(m + " " + n);
            return;
        }
        if (writes) {
            for (size_t k = p->uses.size(); k > 0; --k) code("pop " + lower(p->uses[k - 1]));
            if (p->locals) code("mov sp,bp");
            if (p->framed) code("pop bp");
            if (p->args && in(p->language, " PASCAL BASIC FORTRAN STDCALL "))
                m += " " + std::to_string(p->args);
        }
        code(m);
    }

    // ---------------------------------------------------------------- instructions

    void branch(const std::string& m, const Stmt& s) {
        if (s.args.size() != 1) { refuse("operands of " + m); return; }
        Val v;
        if (!eval(s.args[0], v) || !settle(v, s.args[0])) return;
        std::string op = lower(m) + " ";
        if (!v.reg.empty()) { code(op + v.reg); return; }

        bool distance = v.size == kNear || v.size == kFar;
        bool direct = !v.mem || (distance && !v.bracket && v.regs.empty());
        if (!direct) {
            if (!in(m, " CALL JMP ")) { refuse(m + " through memory"); return; }
            if (v.regs.empty() && distance && !v.sym.empty()) { refuse("[label] as a target"); return; }
            std::string seg, how;
            if (!segmentPrefix(v, seg)) return;
            int farSize = use32 ? 6 : 4, nearSize = use32 ? 4 : 2;
            if (v.size == farSize || v.size == kFar) how = "far ";
            else if (v.size == nearSize)             how = sizeWord(nearSize);
            else if (v.size == 6)                    how = "far dword ";
            else if (v.size != 0 && v.size != kNear) { refuse(m + " through a variable of this size"); return; }
            code(op + how + "[" + (seg.empty() ? "" : seg + ":") + address(v) + "]");
            return;
        }

        const Symbol* y = syms.find(v.sym);
        bool farCall = v.size == kFar && in(m, " CALL JMP ");
        if (farCall) {
            bool own = y && y->kind == SymKind::Code && y->size == kFar && y->segment == segment &&
                       !externs.count(upper(v.sym));
            if (v.sym.empty()) { refuse("far " + m + " to a number"); return; }
            if (!own) { code(op + "SEG " + nm(v.sym) + ":" + v.text); return; }
            if (m == "CALL") code("push cs    ; [t2nt] far call within the segment");
            code(op + v.text);
            return;
        }
        std::vector<Token> t = lexText(s.args[0]);
        bool nearPtr = t.size() > 2 && t[0].is("NEAR") && t[1].is("PTR");
        // these have no long form, and NASM 2.16 stumbles over the word
        if (m[0] == 'L' || m == "JCXZ" || m == "JECXZ") v.isShort = false;
        code(op + (v.isShort ? "short " : nearPtr ? "near " : "") + v.text);
    }
    std::set<std::string> externs;

    // On one line NASM would put the override before REP; TASM puts it behind,
    // and an 8086 resumes an interrupted instruction with the last prefix only.
    void prefixed(const std::string& prefix, const std::string& seg, const std::string& insn) {
        if (!prefix.empty() && !seg.empty()) code(trim(prefix));
        code((seg.empty() ? prefix : seg + " ") + insn);
    }

    // `lods byte ptr es:[si]`: NASM has only lodsb, with the override in front.
    void stringOp(const std::string& m, const Stmt& s, const std::string& prefix) {
        int size = 0;
        std::string seg;
        for (const std::string& a : s.args) {
            Val v;
            if (!eval(a, v)) return;
            if (!v.reg.empty()) { if (v.reg != "dx" && !size) size = v.size; continue; }
            if (v.size > 0) size = v.size;
            bool source = m == "LODS" || m == "OUTS";
            for (const std::string& r : v.regs) if (r == "si" || r == "esi") source = true;
            if (!source) continue;
            v.mem = true;
            if (!segmentPrefix(v, seg)) return;
        }
        if (size != 1 && size != 2 && size != 4) { refuse(m + " without a size"); return; }
        prefixed(prefix, seg, lower(m) + (size == 1 ? "b" : size == 2 ? "w" : "d"));
    }

    void instruction(const Stmt& s) {
        std::string m = upper(s.mnemonic);

        // prefixes: the last one stays on the line, so their order is kept
        std::string prefix;
        for (size_t k = 0; k < s.prefixes.size(); ++k) {
            std::string p = lower(s.prefixes[k]);
            if (p.compare(0, 3, "seg") == 0) p = p.substr(3);
            if (k + 1 < s.prefixes.size()) code(p); else prefix = p + " ";
        }

        if (m == "RET") { ret(s); return; }
        if (in(m, kBranches)) { branch(m, s); return; }
        if (in(m, kStrings)) { stringOp(m, s, prefix); return; }
        if (m == "XLAT") {
            std::string seg;
            if (!s.args.empty()) {
                Val v;
                if (!eval(s.args[0], v)) return;
                v.regs.assign(1, "bx");
                if (!segmentPrefix(v, seg)) return;
            }
            prefixed(prefix, seg, "xlatb");
            return;
        }

        bool x87 = m[0] == 'F';
        if (x87 && wait87 && m[1] != 'N' &&
            !in(m, " FWAIT FINIT FSTCW FSTSW FCLEX FSAVE FSTENV FDISI FENI "))
            code("wait    ; [t2nt] TASM writes this for an 8087");
        if (x87 && s.args.empty()) {
            // without operands these work on st(1),st and pop
            static const char* const pop[][2] = {
                { "FADD", "faddp" }, { "FMUL", "fmulp" }, { "FSUB", "fsubp" }, { "FSUBR", "fsubrp" },
                { "FDIV", "fdivp" }, { "FDIVR", "fdivrp" } };
            for (auto& p : pop) if (m == p[0]) { code(std::string(p[1]) + " st1,st0"); return; }
        }

        // `push di si` is two instructions
        if ((m == "PUSH" || m == "POP") && s.args.size() == 1) {
            std::vector<Token> t = lexText(s.args[0]);
            bool run = t.size() > 1;
            for (const Token& k : t) if (k.kind != Tok::Ident || !isRegister(k.text)) run = false;
            if (run) { for (const Token& k : t) code(lower(m) + " " + lower(k.text)); return; }
        }

        std::vector<Val> v(s.args.size());
        for (size_t k = 0; k < v.size(); ++k) {
            if (trim(s.args[k]).empty()) { refuse("empty operand"); return; }
            if (!eval(s.args[k], v[k]) || !settle(v[k], s.args[k])) return;
        }

        int regSize = 0;
        if (!in(m, kMixed))
            for (size_t k = 0; k < v.size(); ++k) {
                bool count = (k == 1 && in(m, kShifts)) || (k == 2 && in(m, " SHLD SHRD "));
                if (!v[k].reg.empty() && !count) regSize = v[k].size;
                if (v[k].opaque && !v[k].mem && !count) regSize = regSize ? regSize : 0;
            }

        std::string ops;
        for (size_t k = 0; k < v.size(); ++k) {
            Val& x = v[k];
            if (k) ops += ",";
            if (!x.reg.empty()) { ops += x.reg; continue; }
            if (m == "LEA" && k == 1 && !x.sym.empty() && !x.offset) x.mem = true;
            if (!x.mem) {
                if (!x.regs.empty()) { refuse("registers outside brackets: " + s.args[k]); return; }
                if (!x.sym.empty() && !x.offset && x.sym != "$") {
                    refuse("code label " + nm(x.sym) + " as an operand; write OFFSET or PTR");
                    return;
                }
                ops += framed(x);
                continue;
            }
            std::string seg, size;
            if (m != "LEA" && !segmentPrefix(x, seg)) return;
            if (!in(m, kNoSize)) {
                std::vector<Token> t = lexText(s.args[k]);
                bool written = false;
                for (const Token& y : t) if (y.is("PTR")) written = true;
                int n = x.size;
                if (x87 && n == 1) n = 0;
                if (n <= 0 && in(m, " PUSH POP ")) n = use32 ? 4 : 2;
                if (n > 0 && (written || !regSize || n != regSize)) size = sizeWord(n);
            }
            ops += size + "[" + (seg.empty() ? "" : seg + ":") + address(x) + "]";
        }
        if (m == "INT" && ops == "3") { code("int3"); return; }         // TASM writes CC, not CD 03
        code(prefix + lower(m) + (ops.empty() ? "" : " " + ops));
    }

    // ---------------------------------------------------------------- data

    static std::string reserve(int size) {
        switch (size) {
        case 1:  return "resb";
        case 2:  return "resw";
        case 4:  return "resd";
        case 8:  return "resq";
        case 10: return "rest";
        default: return "resw";                                // DF: three words
        }
    }

    // Turn a data list into NASM lines; DUPs and `?` each need their own.
    bool dataLines(const std::vector<std::string>& args, const std::string& mnem,
                   std::vector<std::string>& out) {
        int size = dataSize(mnem);
        std::string run;
        auto flush = [&]() {
            if (!run.empty()) out.push_back(lower(mnem) + " " + run);
            run.clear();
        };
        for (const std::string& a : args) {
            std::vector<Token> t = lexText(a);
            if (t.empty()) { refuse("empty data item"); return false; }

            if (t.size() == 1 && t[0].text == "?") {
                flush();
                out.push_back(reserve(size) + (size == 6 ? " 3" : " 1"));
                continue;
            }

            size_t dup = 0;
            int depth = 0;
            for (size_t k = 0; k < t.size() && !dup; ++k) {
                if (t[k].isPunct("(") || t[k].isPunct("[")) ++depth;
                else if (t[k].isPunct(")") || t[k].isPunct("]")) --depth;
                else if (!depth && t[k].is("DUP")) dup = k;
            }
            if (dup) {
                std::string n;
                std::vector<std::string> inner;
                if (!number(renderTokens(t, 0, dup), n)) return false;
                if (dup + 2 >= t.size() || !t[dup + 1].isPunct("(") || !t.back().isPunct(")")) {
                    refuse("DUP without ( )");
                    return false;
                }
                std::vector<Token> body(t.begin() + (long)dup + 2, t.end() - 1);
                if (!dataLines(splitArgs(body), mnem, inner)) return false;
                flush();
                n = grouped(n);
                if (inner.size() == 1 && inner[0].compare(0, 3, "res") == 0) {
                    size_t sp = inner[0].find(' ');
                    std::string c = inner[0].substr(sp + 1);
                    out.push_back(inner[0].substr(0, sp + 1) + (c == "1" ? n : n + "*" + grouped(c)));
                } else if (inner.size() == 1 && inner[0][0] == 'd') {
                    out.push_back("times " + n + " " + inner[0]);
                } else {
                    out.push_back("%rep " + n);
                    out.insert(out.end(), inner.begin(), inner.end());
                    out.push_back("%endrep");
                }
                continue;
            }

            std::string item;
            if (size == 1 && t.size() == 1 && t[0].kind == Tok::String) {
                item = quoteBytes(decodeString(t[0].text));
            } else if (t.back().kind == Tok::Number && t.back().text.find('.') != std::string::npos) {
                item = renderTokens(t);                          // 1.5, -2.0E+3
            } else {
                Val v;
                if (!eval(a, v)) return false;
                if (!v.reg.empty() || !v.regs.empty() || v.bracket || !v.sreg.empty()) {
                    refuse(a + " in data");
                    return false;
                }
                const Symbol* y = syms.find(v.sym);
                bool base = y && (y->kind == SymKind::SegmentName || y->kind == SymKind::GroupName);
                if (size > 2 && !v.sym.empty() && !v.offset && !base) {
                    if (size != 4) { refuse("pointer of this size"); return false; }
                    flush();                                    // dd label: offset and segment
                    std::string s = v.sym == "$" ? "$" : nm(v.sym);
                    out.push_back("dw " + framed(v) + ",SEG " + s);
                    continue;
                }
                item = framed(v);
            }
            run += (run.empty() ? "" : ",") + item;
        }
        flush();
        return true;
    }

    void emitData(const std::string& name, const std::vector<std::string>& lines) {
        size_t k = 0;
        if (!name.empty()) {
            if (lines.size() == 1) entryPoint(name);
            if (lines.size() == 1) { line(nm(name) + ": " + lines[0]); k = 1; touch(); }
            else label(name);
        }
        for (; k < lines.size(); ++k)
            if (lines[k][0] == '%') line(lines[k]); else code(lines[k]);
    }

    // How many elements a STRUC field reserves.
    std::string elements(const std::vector<std::string>& args, bool bytes) {
        std::string sum;
        for (const std::string& a : args) {
            std::vector<Token> t = lexText(a);
            std::string n = "1";
            size_t dup = 0;
            for (size_t k = 0; k < t.size() && !dup; ++k) if (t[k].is("DUP")) dup = k;
            if (dup && dup + 2 < t.size()) {
                std::string c;
                if (!number(renderTokens(t, 0, dup), c)) return "0";
                std::vector<Token> body(t.begin() + (long)dup + 2, t.end() - 1);
                std::string in_ = elements(splitArgs(body), bytes);
                n = in_ == "1" ? grouped(c) : grouped(c) + "*" + grouped(in_);
            } else if (bytes && t.size() == 1 && t[0].kind == Tok::String) {
                n = std::to_string(decodeString(t[0].text).size());
            }
            sum += (sum.empty() ? "" : "+") + n;
        }
        return sum;
    }

    bool structLines(const std::string& struc, const std::string& arg, std::vector<std::string>& out) {
        std::vector<Token> t = lexText(arg);
        size_t dup = 0;
        for (size_t k = 0; k < t.size() && !dup; ++k) if (t[k].is("DUP")) dup = k;
        if (dup) {
            std::string n;
            if (!number(renderTokens(t, 0, dup), n) || dup + 2 >= t.size()) return false;
            out.push_back("%rep " + n);
            if (!structLines(struc, renderTokens(t, dup + 2, t.size() - 1), out)) return false;
            out.push_back("%endrep");
            return true;
        }
        if (t.size() != 1 || t[0].kind != Tok::Angle) { refuse("initial value " + arg); return false; }
        std::vector<std::string> given = splitList(t[0].text);
        const std::vector<Field>& fields = syms.strucs.at(struc);
        for (size_t k = 0; k < fields.size(); ++k) {
            std::vector<std::string> value = fields[k].args;
            if (k < given.size() && !trim(given[k]).empty()) {
                if (elements(value, true) != "1" || elements(lexedOne(given[k]), true) != "1") {
                    refuse("initial value for array field " + fields[k].name);
                    return false;
                }
                value.assign(1, given[k]);
            }
            if (!dataLines(value, fields[k].mnemonic, out)) return false;
        }
        return true;
    }
    static std::vector<std::string> lexedOne(const std::string& s) { return { s }; }

    // ---------------------------------------------------------------- directives

    void openSegment(const std::string& name, const std::string& attributes) {
        segment = upper(name);
        bool first = opened.insert(segment).second;
        line("SEGMENT " + nm(name) + (first ? attributes : ""));
    }

    void segmentBegin(const Stmt& s) {
        static const std::map<std::string, std::string> al = {
            {"BYTE","1"}, {"WORD","2"}, {"DWORD","4"}, {"PARA","16"}, {"PAGE","256"} };
        std::string a;
        if (s.segCombine == "AT") {
            std::string at;
            if (!number(s.args[0], at)) return;
            a = " ABSOLUTE=" + at;
        } else {
            // unlike NASM, TASM starts from PARA and PRIVATE
            a = " ALIGN=" + al.at(s.segAlign.empty() ? "PARA" : s.segAlign);
            a += " " + (s.segCombine.empty() ? "PRIVATE" : s.segCombine == "MEMORY" ? "PUBLIC" : s.segCombine);
        }
        if (!s.segClass.empty()) a += " CLASS=" + s.segClass;
        if (s.segUse == "USE32") use32Segs.insert(upper(s.label));
        use32 = use32Segs.count(upper(s.label)) != 0;
        openSegment(s.label, a + (use32 ? " USE32" : " USE16"));
    }

    void section(const Stmt& s) {
        std::string n = s.label, a;
        if (n == "_TEXT")         a = " ALIGN=2 PUBLIC CLASS=CODE";
        else if (n == "CODE")     a = " ALIGN=1 PUBLIC CLASS=CODE";
        else if (n == "STACK")    a = " ALIGN=16 STACK CLASS=STACK";
        else if (n == "FAR_DATA" || n == "FAR_BSS") a = " ALIGN=16 PRIVATE CLASS=" + n;
        else if (n == "_BSS")     a = " ALIGN=2 PUBLIC CLASS=BSS";
        else if (n == "CONST")    a = " ALIGN=2 PUBLIC CLASS=CONST";
        else                      a = " ALIGN=2 PUBLIC CLASS=DATA";
        std::string before = segment;
        openSegment(n, a + " USE16");
        if (s.mnemonic == ".STACK") {
            std::string size = "1024";
            if (!s.args.empty() && !number(s.args[0], size)) return;
            code("resb " + size);
            segment = before;
            if (!before.empty()) line("SEGMENT " + nm(before));
        }
    }

    void modelGroup() {
        // `.MODEL` groups its data segments; a flat binary has no groups
        std::string members;
        std::set<std::string> seen;
        for (const Stmt& s : prog)
            if (s.op == Op::SectionDir && seen.insert(upper(s.label)).second) {
                const Symbol* y = syms.find(s.label);
                if (y && y->group == "DGROUP") members += " " + nm(s.label);
            }
        if (members.empty()) return;
        line("%ifidn __OUTPUT_FORMAT__,obj");
        line("GROUP DGROUP" + members);
        line("%endif");
    }

    void org(const Stmt& s) {
        std::string n;
        if (s.args.empty()) { refuse("ORG without an address"); return; }
        std::vector<Token> t = lexText(s.args[0]);
        if (t.size() > 2 && t[0].text == "$" && t[1].isPunct("+")) {
            if (number(renderTokens(t, 2), n)) code("resb " + n);
            return;
        }
        if (!number(s.args[0], n)) return;
        if (!dirty.count(segment) && !orgSegs.count(segment)) {
            // a flat binary starts at the address; an object keeps room for it
            line("%ifidn __OUTPUT_FORMAT__,bin");
            line("org " + n);
            line("%define T2NT_ORG " + grouped(n));
            line("%else");
            line("    resb " + n);
            line("%define T2NT_ORG 0");
            line("%endif");
            orgSegs.insert(segment);
            return;
        }
        code("times " + grouped(n) + "-($-$$" + (orgSegs.count(segment) ? "+T2NT_ORG" : "") + ") db 0");
    }

    // The part after %if / %elif.
    bool condition(const std::string& kw, const std::vector<std::string>& args, std::string& out) {
        std::string a = args.empty() ? "" : trim(args[0]);
        std::vector<Token> t = lexText(a);
        if (kw == "IF1") { out = " 1"; return true; }
        if (kw == "IFDEF" || kw == "IFNDEF") {
            const Symbol* y = syms.find(a);
            if (t.size() != 1 || (y && y->kind != SymKind::Equate)) {
                refuse(kw + " " + a + ": only equates can be tested");
                return false;
            }
            out = (kw == "IFDEF" ? "def " : "ndef ") + (y ? y->name : a);
            return true;
        }
        if (kw == "IFB" || kw == "IFNB") {
            std::string inner = t.empty() || t[0].kind != Tok::Angle ? a : trim(t[0].text);
            auto p = macroParams.find(upper(inner));
            if (inMacro && p != macroParams.end())
                out = (kw == "IFB" ? "empty %" : "nempty %") + std::to_string(p->second);
            else
                out = (inner.empty() == (kw == "IFB")) ? " 1" : " 0";
            return true;
        }
        if (kw.compare(0, 5, "IFIDN") == 0 || kw.compare(0, 5, "IFDIF") == 0) {
            if (args.size() != 2) { refuse(kw + " needs two arguments"); return false; }
            std::string b = trim(args[1]);
            if (kw.back() == 'I') { a = upper(a); b = upper(b); }
            out = ((a == b) == (kw.compare(0, 5, "IFIDN") == 0)) ? " 1" : " 0";
            return true;
        }
        if (kw != "IF" && kw != "IFE") { refuse(kw); return false; }
        std::string n;
        if (!number(a, n)) return false;
        out = kw == "IF" ? " " + n : " (" + n + ") == 0";
        return true;
    }

    void equ(const Stmt& s) {
        const std::string name = nm(s.label);
        if (s.op == Op::Equ && s.args.size() == 1 && lexText(s.args[0]).size() == 1 &&
            lexText(s.args[0])[0].kind == Tok::Angle) {
            note(s.label + " is text, replaced where it was used");
            line("%define " + name);
            return;
        }
        if (s.args.size() > 1) {                                // a list for DB
            std::string all;
            for (const std::string& a : s.args) {
                std::vector<std::string> l;
                if (!dataLines({ a }, "DB", l) || l.size() != 1) return;
                all += (all.empty() ? "" : ",") + l[0].substr(3);
            }
            line("%define " + name + " " + all);
            return;
        }
        std::string src = s.args.empty() ? "" : trim(s.args[0]), err;
        Val v;
        if (!evaluate(src, ctx(), v, err)) {
            note(s.label + " EQU " + src + "  (" + err + ")");
            diags.push_back("line " + std::to_string(s.line) + ": equate " + s.label + ": " + err);
            return;
        }
        // An equate for a register, an address or a typed operand is not a
        // number. Its meaning goes into the instructions that use it.
        bool isNumber = v.pure() && !v.size && v.strucType.empty() && !v.offset;
        if (!isNumber && v.sym != "$") {
            note(s.label + " EQU " + src + "  (used by value)");
            return;
        }
        const Symbol* y = syms.find(s.label);
        bool again = s.op == Op::Assign && y && y->defs > 1;
        if (again || preproc.count(upper(s.label))) line("%assign " + name + " " + v.text);
        else                                        line(name + " EQU " + v.text);
    }

    // Names %if, %ifdef and %rep look at must be preprocessor symbols.
    void findPreprocessorNames() {
        std::vector<std::string> todo;
        auto take = [&](const std::string& s) {
            for (const Token& t : lexText(s)) if (t.kind == Tok::Ident) todo.push_back(upper(t.text));
        };
        for (const Stmt& s : prog) {
            if (s.op == Op::IfDir || s.op == Op::ElseDir || s.op == Op::ReptBegin)
                for (const std::string& a : s.args) take(a);
            if (s.op == Op::Data || s.op == Op::StrucInst)
                for (const std::string& a : s.args) if (upper(a).find("DUP") != std::string::npos) {
                    std::vector<Token> t = lexText(a);
                    int dups = 0;
                    for (const Token& x : t) if (x.is("DUP")) ++dups;
                    if (dups > 1 || a.find('?') != std::string::npos || s.op == Op::StrucInst) take(a);
                }
        }
        while (!todo.empty()) {
            std::string n = todo.back();
            todo.pop_back();
            const Symbol* y = syms.find(n);
            if (y && y->kind != SymKind::Equate) continue;
            if (preproc.insert(n).second && y) take(y->value);
        }
    }

    void statement(const Stmt& s, size_t index);
    std::set<size_t> lateGlobals;
};

void Gen::statement(const Stmt& s, size_t index) {
    // code begins: whatever ARG, LOCAL and USES asked for comes first
    switch (s.op) {
    case Op::Instruction: case Op::MacroCall: case Op::LabelOnly: case Op::Label:
    case Op::Data: case Op::StrucInst: case Op::ReptBegin:
        if (!inMacro) prologue();
        break;
    default: break;
    }

    switch (s.op) {
    case Op::Blank:
        if (s.hasComment) o << ";" << safe(s.comment);
        o << "\n";
        break;

    case Op::Verbatim:
        o << ";" << safe(s.raw) << "\n";
        break;

    case Op::Unsupported:
        if (!s.label.empty() && syms.find(s.label) && syms.find(s.label)->kind == SymKind::Code)
            label(s.label);
        refuse(s.args.empty() ? s.mnemonic : s.args[0]);
        break;

    case Op::CpuDirective: {
        std::string c = s.mnemonic;
        if (c == "8087") { wait87 = true; note(".8087"); break; }
        if (c.size() == 3 && c.substr(1) == "87") { wait87 = false; note("." + c + " (NASM has no separate FPU level)"); break; }
        if (c == "N87" || c == "NO87") { note("." + c); break; }
        while (!std::isdigit((unsigned char)c.back())) c.pop_back();
        wait87 = c == "8086" || c == "186";
        line("CPU " + c);
        break;
    }

    case Op::ModelDirective: {
        std::string t = ".MODEL";
        for (size_t k = 0; k < s.args.size(); ++k) t += (k ? "," : " ") + s.args[k];
        note(t);
        modelAssume();
        modelGroup();
        if (in(syms.language, " C CPP SYSCALL STDCALL "))
            diags.push_back("line " + std::to_string(s.line) + ": language " + syms.language +
                            ": TASM puts an underscore in front of public names, this output does not");
        break;
    }

    case Op::SectionDir:   section(s); break;
    case Op::SegmentBegin: segmentBegin(s); break;

    case Op::SegmentEnd:
        note(s.label + " ENDS");
        segment = upper(s.args[0]);
        use32 = use32Segs.count(segment) != 0;
        if (!segment.empty()) line("SEGMENT " + nm(s.args[0]));
        break;

    case Op::GroupDir: {
        std::string m;
        for (const std::string& a : s.args) m += " " + nm(trim(a));
        line("GROUP " + nm(s.label) + m);
        break;
    }

    case Op::Assume: {
        std::string t;
        for (const std::string& a : s.args) t += (t.empty() ? " " : ",") + trim(a);
        note("ASSUME" + t);
        assume = parseAssume(s.args, assume);
        break;
    }

    case Op::ProcBegin: {
        label(s.label);
        Proc p;
        p.name = s.label;
        p.dist = s.procDist;
        p.language = s.language;
        p.uses = s.uses;
        procs.push_back(p);
        note("PROC " + s.procDist + (s.language.empty() ? "" : " " + s.language));
        if (!s.vars.empty()) declare(s.vars, true, "");
        break;
    }

    case Op::ProcVars: {
        Proc& p = procs.back();
        if (p.started) { refuse("ARG, LOCAL or USES after the first instruction"); break; }
        p.uses.insert(p.uses.end(), s.uses.begin(), s.uses.end());
        std::string t = s.mnemonic;
        if (s.vars.empty()) for (const std::string& u : s.uses) t += " " + u;
        note(trim(s.raw.substr(0, s.raw.find(';'))));
        if (!s.vars.empty()) declare(s.vars, s.mnemonic == "ARG", s.varSize);
        break;
    }

    case Op::ProcEnd:
        note(s.label + " ENDP");
        if (!procs.empty()) procs.pop_back();
        break;

    case Op::Public:
        for (const std::string& a : s.args) {
            std::vector<Token> t = lexText(a);
            if (t.size() != 1) { refuse("PUBLIC " + a); continue; }
            if (lateGlobals.count(index)) note("PUBLIC " + t[0].text + "  (declared at the top)");
            else line("GLOBAL " + nm(t[0].text));
        }
        break;

    case Op::Extern:
        for (const std::string& a : s.args) {
            std::vector<Token> t = lexText(a);
            size_t k = t.size() > 1 && t[1].kind == Tok::Ident ? 1 : 0;
            if (t.empty()) continue;
            externs.insert(upper(t[k].text));
            // the offset counts from the segment it is declared in, or its group
            const Symbol* g = syms.find(s.label);
            std::string wrt = g ? ":WRT " + nm(g->group.empty() ? s.label : g->group) : "";
            line("EXTERN " + nm(t[k].text) + wrt + "    ; [t2nt] " + renderTokens(t));
        }
        break;

    case Op::Equ:
    case Op::Assign:
        equ(s);
        break;

    case Op::Label:
        label(s.label);
        break;

    case Op::LabelOnly:
        label(s.label);
        break;

    case Op::StrucBegin:
        line("struc " + nm(s.label));
        inStruc = true;
        break;

    case Op::StrucEnd:
        line("endstruc");
        inStruc = false;
        break;

    case Op::StrucInst: {
        std::vector<std::string> l;
        std::string struc = upper(s.mnemonic);
        if (s.args.size() != 1) { refuse("initial values of " + s.mnemonic); break; }
        if (!structLines(struc, s.args[0], l)) break;
        if (!s.label.empty()) label(s.label);
        note(s.mnemonic + " " + s.args[0]);
        emitData("", l);
        break;
    }

    case Op::MacroBegin: {
        inMacro = true;
        macroParams.clear();
        int n = 0;
        std::string names;
        for (const std::string& p : s.macroParams) {
            macroParams[upper(trim(p))] = ++n;
            names += " " + trim(p);
        }
        line("%imacro " + s.label + " 0" + (n ? "-" + std::to_string(n) : "") +
             (n ? "    ; [t2nt] parameters:" + names : ""));
        savedAssume = assume;
        assumeKnown = s.assume != "?";
        if (assumeKnown) parseState(s.assume);
        break;
    }

    case Op::MacroLocal:
        for (const std::string& a : s.args) {
            std::string n = upper(trim(a));
            syms.localNames[n] = "%%" + trim(a);
            macroLocals.push_back(n);
        }
        note("LOCAL labels are %%name");
        break;

    case Op::MacroEnd:
        line("%endmacro");
        for (const std::string& n : macroLocals) syms.localNames.erase(n);
        macroLocals.clear();
        inMacro = false;
        assume = savedAssume;
        assumeKnown = true;
        break;

    case Op::MacroCall: {
        std::string a;
        bool ok = true;
        for (size_t k = 0; k < s.args.size() && ok; ++k) {
            Val v;
            if (k) a += ", ";
            if (trim(s.args[k]).empty()) continue;
            ok = eval(s.args[k], v);
            a += v.reg.empty() ? v.text : v.reg;
        }
        if (!ok) break;
        if (!s.label.empty()) o << nm(s.label) << ":\n";
        code(syms.find(s.mnemonic)->name + (a.empty() ? "" : " " + a));
        break;
    }

    case Op::IfDir: {
        std::string c;
        if (condition(s.mnemonic, s.args, c)) line("%if" + c);
        else line("%if 0");
        break;
    }

    case Op::ElseDir: {
        std::string c;
        if (s.mnemonic == "ELSE") line("%else");
        else if (condition(s.mnemonic.substr(4), s.args, c)) line("%elif" + c);
        else line("%elif 0");
        break;
    }

    case Op::EndifDir:
        line("%endif");
        break;

    case Op::Org:
        org(s);
        break;

    case Op::Even: {
        std::string n = "2";
        if (!s.args.empty() && !number(s.args[0], n)) break;
        code("align " + n);
        break;
    }

    case Op::End_:
        note("END" + (s.args.empty() ? "" : " " + trim(s.args[0]) + "  (entry point: ..start)"));
        break;

    case Op::Data: {
        if (inStruc) {
            int size = dataSize(s.mnemonic);
            std::string n = elements(s.args, size == 1);
            line("    " + (s.label.empty() ? "" : "." + s.label + ": ") + reserve(size) + " " +
                 (size == 6 ? "3*" + grouped(n) : n));
            break;
        }
        std::vector<std::string> l;
        if (dataLines(s.args, s.mnemonic, l)) emitData(s.label, l);
        break;
    }

    case Op::Instruction:
        if (!s.label.empty()) {
            entryPoint(s.label);
            o << nm(s.label) << ":\n";
            touch();
        }
        instruction(s);
        break;

    case Op::ReptBegin: {
        std::string n = "1";
        if (s.args.empty()) refuse("REPT without a count");
        else if (!number(s.args[0], n)) n = "0";
        line("%rep " + n);
        break;
    }

    case Op::ReptEnd:
        line("%endrep");
        break;

    case Op::ModeDir: {
        std::string t = s.mnemonic;
        for (size_t k = 0; k < s.args.size(); ++k) t += (k ? "," : " ") + trim(s.args[k]);
        note(t);
        break;
    }
    }
}

std::string Gen::run(const std::string& srcName) {
    findPreprocessorNames();

    // NASM wants GLOBAL before the definition; TASM does not care
    std::map<std::string, size_t> defined;
    bool tiny = false;
    for (size_t k = 0; k < prog.size(); ++k) {
        const Stmt& s = prog[k];
        if (s.op == Op::Org) tiny = true;
        if (s.op == Op::End_ && !s.args.empty()) entry = upper(trim(s.args[0]));
        if (!s.label.empty() && s.op != Op::Extern && s.op != Op::SegmentBegin)
            defined.emplace(upper(s.label), k);
        if (s.op == Op::Public)
            for (const std::string& a : s.args)
                if (defined.count(upper(trim(a)))) { lateGlobals.insert(k); early.insert(upper(trim(a))); }
    }
    for (size_t k : lateGlobals)
        for (const std::string& a : prog[k].args) early.insert(upper(trim(a)));

    std::string file = srcName.substr(srcName.find_last_of("/\\") + 1);
    o << "; ---------------------------------------------------------------\n"
      << "; Generated by t2nt (TASM -> NASM) from " << file << "\n"
      << "; Assemble with:  nasm -f obj  <this file>       (linkable OMF)\n";
    if (tiny)
        o << ";            or:  nasm -f bin -o out.com <file>\n";
    o << "; ---------------------------------------------------------------\n\n"
      << "BITS 16\nCPU 8086\n";
    for (const std::string& n : early) o << "GLOBAL " << nm(n) << "\n";
    o << "\n";

    for (size_t k = 0; k < prog.size(); ++k) {
        cur = &prog[k];
        commentDone = false;
        statement(prog[k], k);
        if (cur->hasComment && !commentDone && cur->op != Op::Blank && cur->op != Op::Verbatim)
            o << "    ;" << safe(cur->comment) << "\n";
    }
    return o.str();
}

} // namespace

std::string generateNasm(const std::vector<Stmt>& prog, const SymbolTable& syms,
                         const std::string& srcName, std::vector<std::string>& diags) {
    return Gen(prog, syms, diags).run(srcName);
}

} // namespace t2nt
