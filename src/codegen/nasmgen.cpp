// t2nt code generator - emits NASM from the parsed TASM IR.
//
// The substantive translations, in rough order of how often they bite:
//
//   1. Memory semantics.  TASM `mov ax,var` loads CONTENTS; NASM loads the
//      ADDRESS.  Bare references to known data symbols gain brackets.
//   2. `byte ptr X`         -> `byte [X]`
//   3. `es:[di]`            -> `[es:di]`      (override moves inside brackets)
//   4. `offset X`           -> `X`
//   5. `var[bx]`            -> `[var+bx]`
//   6. SEGMENT/ENDS         -> NASM obj-format SEGMENT
//   7. PROC/ENDP            -> plain labels
//   8. MACRO/ENDM + IFNB    -> %macro/%endmacro + %if %0 >= n
//   9. `N dup(v)`           -> `times N db v`  /  `resb N` when v is `?`
//  10. PUBLIC/EXTRN         -> GLOBAL/EXTERN

#include "../t2nt.h"
#include <sstream>
#include <algorithm>
#include <map>
#include <cctype>

namespace t2nt {

namespace {

struct Ctx {
    const SymbolTable*                  syms = nullptr;
    std::map<std::string, int>          macroParams;   // upper(name) -> 1-based
    bool                                inMacro = false;
    bool                                usedSegments = false;
    std::vector<std::string>*           diags = nullptr;
};

bool isSizeWord(const std::string& s) {
    return ieq(s, "BYTE") || ieq(s, "WORD") || ieq(s, "DWORD") ||
           ieq(s, "QWORD") || ieq(s, "TBYTE") || ieq(s, "FWORD");
}

std::string alignValue(const std::string& a) {
    if (ieq(a, "BYTE"))  return "1";
    if (ieq(a, "WORD"))  return "2";
    if (ieq(a, "DWORD")) return "4";
    if (ieq(a, "PARA"))  return "16";
    if (ieq(a, "PAGE"))  return "256";
    return "";
}

std::string stripQuotes(const std::string& s) {
    if (s.size() >= 2 && (s.front() == '\'' || s.front() == '"') && s.back() == s.front())
        return s.substr(1, s.size() - 2);
    return s;
}

// TASM `LOCALS @@` scopes labels to the enclosing PROC; NASM spells the same
// idea with a leading dot. @@Low -> .Low
std::string fixLocals(const std::string& in) {
    if (in.find('@') == std::string::npos) return in;
    std::vector<Token> t = lexText(in);
    bool changed = false;
    for (Token& tk : t) {
        if (tk.kind == Tok::Ident && tk.text.size() > 2 &&
            tk.text[0] == '@' && tk.text[1] == '@') {
            tk.text = "." + tk.text.substr(2);
            changed = true;
        }
    }
    return changed ? renderTokens(t) : in;
}

// A TASM label may collide with a NASM directive - DOS Navigator's GETCPU.ASM
// really does declare `CPU PROC NEAR`. NASM's `$` prefix forces the token to
// be read as an identifier; the symbol keeps its original name, so references
// elsewhere still resolve.
bool isNasmReserved(const std::string& s) {
    static const char* kw[] = {
        "CPU","BITS","SECTION","SEGMENT","GROUP","ORG","ABSOLUTE","EXTERN",
        "GLOBAL","COMMON","STRUC","ENDSTRUC","ISTRUC","IEND","TIMES","EQU",
        "SEG","WRT","REL","ABS","DEFAULT","FLOAT","WARNING","USE16","USE32",
        "ALIGN","ALIGNB","INCBIN","DB","DW","DD","DQ","DT","DO","RESB","RESW",
        "RESD","RESQ","REST", nullptr };
    std::string u = upper(s);
    for (int i = 0; kw[i]; ++i) if (u == kw[i]) return true;
    return false;
}

std::string safeLabel(const std::string& s) {
    return isNasmReserved(s) ? ("$" + s) : s;
}

// TASM spells expression operators as words (`not trapflag`, `1 shl 4`);
// NASM uses C-style symbols. Only applied inside operands, where these
// cannot be instruction mnemonics.
std::string fixOperators(const std::string& in) {
    std::vector<Token> t = lexText(in);
    bool changed = false;
    for (Token& tk : t) {
        if (tk.kind != Tok::Ident) continue;
        std::string u = upper(tk.text), r;
        if      (u == "NOT") r = "~";
        else if (u == "SHL") r = "<<";
        else if (u == "SHR") r = ">>";
        else if (u == "AND") r = "&";
        else if (u == "OR")  r = "|";
        else if (u == "XOR") r = "^";
        else if (u == "MOD") r = "%";
        else continue;
        tk.text = r;
        tk.kind = Tok::Punct;
        changed = true;
    }
    return changed ? renderTokens(t) : in;
}

// ------------------------------------------------------- operand rewriting

// Rewrite one TASM operand into NASM form.
std::string transformOperand(const std::string& in, const Ctx& ctx) {
    std::string src = trim(in);
    if (src.empty()) return src;

    std::vector<Token> t = lexText(src);
    if (t.empty()) return src;

    size_t i = 0;
    std::string sizePrefix;   // byte/word/... kept, `ptr` dropped
    std::string distPrefix;   // short/near/far kept for branches

    // leading SHORT / NEAR / FAR
    while (i < t.size() && t[i].kind == Tok::Ident &&
           (ieq(t[i].text, "SHORT") || ieq(t[i].text, "NEAR") || ieq(t[i].text, "FAR"))) {
        distPrefix += lower(t[i].text) + " ";
        ++i;
    }

    // leading size keyword, optionally followed by PTR
    if (i < t.size() && t[i].kind == Tok::Ident && isSizeWord(t[i].text)) {
        sizePrefix = lower(t[i].text) + " ";
        ++i;
        if (i < t.size() && t[i].kind == Tok::Ident && ieq(t[i].text, "PTR")) ++i;
    }
    // bare PTR with no size (rare)
    if (i < t.size() && t[i].kind == Tok::Ident && ieq(t[i].text, "PTR")) ++i;

    // OFFSET x  -> x   (address, so no brackets)
    if (i < t.size() && t[i].kind == Tok::Ident && ieq(t[i].text, "OFFSET")) {
        ++i;
        return trim(distPrefix + sizePrefix + renderTokens(t, i));
    }
    // SEG x -> SEG x (NASM supports SEG in obj format)
    if (i < t.size() && t[i].kind == Tok::Ident && ieq(t[i].text, "SEG")) {
        return trim(distPrefix + sizePrefix + "SEG " + renderTokens(t, i + 1));
    }

    // segment override:  ES:[di]  /  ES:var
    std::string segOverride;
    if (i + 1 < t.size() && t[i].kind == Tok::Ident && isSegReg(t[i].text) &&
        t[i + 1].isPunct(":")) {
        segOverride = lower(t[i].text);
        i += 2;
    }

    // TASM allows the size AFTER the override too: `ds:word ptr [10h*4]`.
    if (i < t.size() && t[i].kind == Tok::Ident && isSizeWord(t[i].text)) {
        if (sizePrefix.empty()) sizePrefix = lower(t[i].text) + " ";
        ++i;
        if (i < t.size() && t[i].kind == Tok::Ident && ieq(t[i].text, "PTR")) ++i;
    }

    // What remains is the core operand.
    std::string core = renderTokens(t, i);
    std::vector<Token> ct = lexText(core);
    if (ct.empty()) return trim(distPrefix + sizePrefix + core);

    bool bracketed = ct[0].isPunct("[");

    // var[bx]  ->  [var+bx]
    if (!bracketed && ct.size() >= 2 && ct[0].kind == Tok::Ident) {
        size_t open = 1;
        if (open < ct.size() && ct[open].isPunct("[")) {
            std::string base  = ct[0].text;
            std::string index = renderTokens(ct, open + 1, ct.size());
            // drop the trailing ']'
            if (!index.empty() && index.back() == ']') index.pop_back();
            std::string inner = base + "+" + index;
            if (!segOverride.empty()) inner = segOverride + ":" + inner;
            return trim(distPrefix + sizePrefix + "[" + inner + "]");
        }
    }

    if (bracketed) {
        // TASM also writes the size INSIDE the brackets:
        //     mov [word ptr CodeTable+2], bx
        // NASM wants it outside and has no `ptr`, so hoist and drop.
        size_t b = 1, e = ct.size();
        while (e > b && !ct[e - 1].isPunct("]")) --e;   // e = index of ']'
        if (e > b) --e; else e = ct.size();
        // re-find: ct[0]=='[', ct[e]==']'
        e = ct.size();
        for (size_t k = ct.size(); k > 0; --k)
            if (ct[k - 1].isPunct("]")) { e = k - 1; break; }

        if (b < e && ct[b].kind == Tok::Ident && isSizeWord(ct[b].text)) {
            if (sizePrefix.empty()) sizePrefix = lower(ct[b].text) + " ";
            ++b;
            if (b < e && ct[b].kind == Tok::Ident && ieq(ct[b].text, "PTR")) ++b;
        } else if (b < e && ct[b].kind == Tok::Ident && ieq(ct[b].text, "PTR")) {
            ++b;
        }
        // a segment override may also sit inside: [es:di] stays as is
        std::string inner = renderTokens(ct, b, e);
        if (!segOverride.empty()) inner = segOverride + ":" + inner;
        return trim(distPrefix + sizePrefix + "[" + inner + "]");
    }

    // Bare single identifier: bracket it only if it names data.
    if (ct.size() == 1 && ct[0].kind == Tok::Ident) {
        const std::string& nm = ct[0].text;
        if (isRegister(nm)) return trim(distPrefix + sizePrefix + core);
        // macro parameters are textual, never data
        if (ctx.inMacro && ctx.macroParams.count(upper(nm)))
            return trim(distPrefix + sizePrefix + core);
        if (ctx.syms && ctx.syms->isMemory(nm)) {
            std::string inner = nm;
            if (!segOverride.empty()) inner = segOverride + ":" + inner;
            return trim(distPrefix + sizePrefix + "[" + inner + "]");
        }
        return trim(distPrefix + sizePrefix + core);
    }

    if (!segOverride.empty())
        return trim(distPrefix + sizePrefix + "[" + segOverride + ":" + core + "]");

    return trim(distPrefix + sizePrefix + core);
}

// Replace macro parameter names with %1, %2, ...
std::string substParams(const std::string& in, const Ctx& ctx) {
    if (!ctx.inMacro || ctx.macroParams.empty()) return in;
    std::vector<Token> t = lexText(in);
    bool changed = false;
    for (Token& tk : t) {
        if (tk.kind != Tok::Ident) continue;
        auto it = ctx.macroParams.find(upper(tk.text));
        if (it != ctx.macroParams.end()) {
            tk.text = "%" + std::to_string(it->second);
            tk.kind = Tok::Number;   // render without spacing surprises
            changed = true;
        }
    }
    return changed ? renderTokens(t) : in;
}

std::string operandList(const std::vector<std::string>& args, const Ctx& ctx) {
    std::string out;
    for (size_t k = 0; k < args.size(); ++k) {
        if (k) out += ", ";
        out += fixOperators(fixLocals(substParams(transformOperand(args[k], ctx), ctx)));
    }
    return out;
}

// TASM accepts `PUSH Di Si` (and POP) as shorthand for two instructions.
// NASM takes one operand per instruction, so split on whitespace-separated
// registers. Returns empty when the operand is not that shorthand.
std::vector<std::string> splitRegRun(const std::vector<std::string>& args) {
    std::vector<std::string> regs;
    if (args.size() != 1) return {};
    std::vector<Token> t = lexText(trim(args[0]));
    if (t.size() < 2) return {};
    for (const Token& tk : t) {
        if (tk.kind != Tok::Ident || !isRegister(tk.text)) return {};
        regs.push_back(tk.text);
    }
    return regs;
}

// ------------------------------------------------------------ data emission

std::string sizeToRes(const std::string& mnem) {
    if (mnem == "DB") return "resb";
    if (mnem == "DW") return "resw";
    if (mnem == "DD") return "resd";
    if (mnem == "DQ") return "resq";
    if (mnem == "DT") return "rest";
    if (mnem == "DF") return "resd";
    return "resb";
}

// Handle `N dup (v)` and `?`.
bool emitDataArg(const std::string& arg, const std::string& mnem,
                 std::string& out) {
    std::vector<Token> t = lexText(trim(arg));
    if (t.empty()) return false;

    // bare '?'
    if (t.size() == 1 && t[0].kind == Tok::Ident && t[0].text == "?") {
        out = sizeToRes(mnem) + " 1";
        return true;
    }
    // N dup (v)
    if (t.size() >= 4 && t[1].kind == Tok::Ident && ieq(t[1].text, "DUP")) {
        std::string count = t[0].text;
        std::string inner = renderTokens(t, 3, t.size());
        if (!inner.empty() && inner.back() == ')') inner.pop_back();
        inner = trim(inner);
        if (inner == "?") out = sizeToRes(mnem) + " " + count;
        else              out = "times " + count + " " + lower(mnem) + " " + inner;
        return true;
    }
    return false;
}

} // namespace

// ------------------------------------------------------------------ driver

std::string generateNasm(const std::vector<Stmt>& prog, const SymbolTable& syms,
                         const std::string& srcName,
                         std::vector<std::string>& diags) {
    std::ostringstream o;
    Ctx ctx;
    ctx.syms  = &syms;
    ctx.diags = &diags;

    std::string cpu = "8086";
    bool sawSegment = false, sawModel = false;
    for (const Stmt& s : prog) {
        if (s.op == Op::SegmentBegin) sawSegment = true;
        if (s.op == Op::ModelDirective) sawModel = true;
        if (s.op == Op::CpuDirective) {
            std::string d = upper(s.mnemonic);
            if (d.size() > 1) d = d.substr(1);
            while (!d.empty() && (d.back() == 'P' || d.back() == 'C')) d.pop_back();
            if (d == "8086" || d == "186" || d == "286" || d == "386" ||
                d == "486"  || d == "586" || d == "686")
                cpu = d;
        }
    }

    o << "; ---------------------------------------------------------------\n";
    o << "; Generated by t2nt (TASM -> NASM) from " << srcName << "\n";
    o << "; Assemble with:  nasm -f obj  <this file>       (linkable OMF)\n";
    o << ";            or:  nasm -f bin -o out.com <file>  (.MODEL TINY/ORG 100h)\n";
    o << "; ---------------------------------------------------------------\n\n";
    o << "BITS 16\n";
    o << "CPU " << cpu << "\n\n";

    auto emitComment = [&](const Stmt& s) {
        if (!s.comment.empty()) o << "    ;" << s.comment;
    };

    // Track open macro parameter scope.
    for (const Stmt& s : prog) {
        switch (s.op) {

        case Op::Blank:
            if (!s.comment.empty()) o << ";" << s.comment;
            o << "\n";
            break;

        case Op::CpuDirective:
            o << "; [t2nt] " << s.mnemonic << " -> CPU directive emitted in prologue";
            emitComment(s);
            o << "\n";
            break;

        case Op::ModelDirective:
            o << "; [t2nt] .MODEL";
            for (size_t k = 0; k < s.args.size(); ++k) o << (k ? "," : " ") << s.args[k];
            o << "  (NASM has no memory model; sections emitted explicitly)";
            emitComment(s);
            o << "\n";
            break;

        case Op::SectionDir: {
            std::string d = upper(s.mnemonic);
            if (d == ".CODE")       o << "section .text";
            else if (d == ".DATA")  o << "section .data";
            else if (d == ".DATA?") o << "section .bss";
            else if (d == ".CONST") o << "section .rodata";
            else if (d == ".STACK") o << "section .stack stack";
            else                    o << "; [t2nt] " << s.mnemonic;
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::SegmentBegin: {
            o << "SEGMENT " << s.label;
            std::string av = alignValue(s.segAlign);
            if (!av.empty()) o << " ALIGN=" << av;
            if (!s.segCombine.empty() && !ieq(s.segCombine, "PRIVATE"))
                o << " " << s.segCombine;
            if (!s.segClass.empty()) o << " CLASS=" << stripQuotes(s.segClass);
            o << (s.use16 ? " USE16" : " USE32");
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::SegmentEnd:
            o << "; [t2nt] " << s.label << " ENDS  (NASM segments end implicitly)";
            emitComment(s);
            o << "\n";
            break;

        case Op::GroupDir:
            o << "GROUP " << s.label;
            for (const std::string& a : s.args) o << " " << trim(a);
            emitComment(s);
            o << "\n";
            break;

        case Op::Assume:
            o << "; [t2nt] ASSUME dropped (NASM has no ASSUME):";
            for (size_t k = 0; k < s.args.size(); ++k) o << (k ? "," : " ") << trim(s.args[k]);
            emitComment(s);
            o << "\n";
            break;

        case Op::ProcBegin:
            o << safeLabel(fixLocals(s.label)) << ":";
            if (!s.procDist.empty()) o << "    ; [t2nt] PROC " << s.procDist;
            emitComment(s);
            o << "\n";
            break;

        case Op::ProcEnd:
            o << "; [t2nt] " << s.label << " ENDP";
            emitComment(s);
            o << "\n";
            break;

        case Op::Public:
            for (const std::string& a : s.args) {
                std::string n = trim(a);
                if (!n.empty()) o << "GLOBAL " << n << "\n";
            }
            break;

        case Op::Extern:
            for (const std::string& a : s.args) {
                std::vector<Token> at = lexText(trim(a));
                if (at.empty()) continue;
                o << "EXTERN " << at[0].text;
                if (at.size() >= 3 && at[1].isPunct(":"))
                    o << "    ; [t2nt] was " << at[0].text << ":" << at[2].text;
                o << "\n";
            }
            break;

        case Op::Equ: {
            if (s.args.size() > 1) {
                // NASM EQU takes a single value; a list must become a macro.
                o << "%define " << s.label << " ";
                for (size_t k = 0; k < s.args.size(); ++k)
                    o << (k ? "," : "") << trim(s.args[k]);
                o << "    ; [t2nt] multi-value EQU -> %define";
            } else {
                std::string v = s.args.empty() ? "" : trim(s.args[0]);
                std::string vu = upper(v);
                // NASM's EQU holds a number, not a memory reference; TASM's
                // `Result EQU (DWORD PTR [BP+14])` is a textual alias.
                bool isMemAlias = v.find('[') != std::string::npos ||
                                  vu.find("PTR") != std::string::npos;
                if (isMemAlias) {
                    std::string inner = v;
                    // strip one layer of wrapping parentheses
                    if (inner.size() >= 2 && inner.front() == '(' && inner.back() == ')')
                        inner = trim(inner.substr(1, inner.size() - 2));
                    o << "%define " << s.label << " " << transformOperand(inner, ctx)
                      << "    ; [t2nt] memory-alias EQU -> %define";
                } else {
                    o << s.label << " EQU " << v;
                }
            }
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::Assign:
            o << "%assign " << s.label << " " << (s.args.empty() ? "0" : trim(s.args[0]));
            emitComment(s);
            o << "\n";
            break;

        case Op::Label: {
            std::string ty = s.args.empty() ? "" : upper(trim(s.args[0]));
            o << safeLabel(fixLocals(s.label)) << ":    ; [t2nt] LABEL " << ty;
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::LabelOnly:
            o << safeLabel(fixLocals(s.label)) << ":";
            emitComment(s);
            o << "\n";
            break;

        case Op::StrucBegin:
            o << "struc " << s.label;
            emitComment(s);
            o << "\n";
            break;

        case Op::StrucEnd:
            o << "endstruc";
            emitComment(s);
            o << "\n";
            break;

        case Op::MacroBegin: {
            ctx.inMacro = true;
            ctx.macroParams.clear();
            int idx = 1;
            for (const std::string& p : s.macroParams) {
                std::string n = trim(p);
                if (!n.empty()) ctx.macroParams[upper(n)] = idx++;
            }
            int n = (int)ctx.macroParams.size();
            o << "%macro " << s.label << " ";
            if (n == 0) o << "0";
            else        o << "0-" << n;      // all params optional, matching TASM
            o << "    ; [t2nt] params:";
            for (const std::string& p : s.macroParams) o << " " << trim(p);
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::MacroEnd:
            o << "%endmacro";
            emitComment(s);
            o << "\n";
            ctx.inMacro = false;
            ctx.macroParams.clear();
            break;

        case Op::IfDir: {
            std::string d = upper(s.mnemonic);
            std::string a = s.args.empty() ? "" : trim(s.args[0]);
            if ((d == "IFNB" || d == "IFB") && ctx.inMacro) {
                // <param> -> argument-count test
                std::string inner = a;
                if (inner.size() >= 2 && inner.front() == '<' && inner.back() == '>')
                    inner = inner.substr(1, inner.size() - 2);
                auto it = ctx.macroParams.find(upper(trim(inner)));
                if (it != ctx.macroParams.end()) {
                    if (d == "IFNB") o << "%if %0 >= " << it->second;
                    else             o << "%if %0 < "  << it->second;
                    o << "    ; [t2nt] " << d << " <" << inner << ">";
                } else {
                    o << "%if 1    ; [t2nt] UNRESOLVED " << d << " " << a;
                    diags.push_back("line " + std::to_string(s.line) + ": " + d +
                                    " on non-parameter '" + inner + "' - review manually");
                }
            } else if (d == "IFDEF")  { o << "%ifdef "  << a; }
            else if (d == "IFNDEF")   { o << "%ifndef " << a; }
            else if (d == "IFE")      { o << "%if ("    << a << ") == 0"; }
            else if (d == "IF")       { o << "%if "     << a; }
            else {
                o << "%if 1    ; [t2nt] UNSUPPORTED " << d << " " << a;
                diags.push_back("line " + std::to_string(s.line) + ": " + d +
                                " not translated - review manually");
            }
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::ElseDir:
            o << (upper(s.mnemonic) == "ELSEIF" ? "%elif " : "%else");
            if (upper(s.mnemonic) == "ELSEIF" && !s.args.empty()) o << trim(s.args[0]);
            emitComment(s);
            o << "\n";
            break;

        case Op::EndifDir:
            o << "%endif";
            emitComment(s);
            o << "\n";
            break;

        case Op::Org:
            o << "org " << (s.args.empty() ? "0" : trim(s.args[0]));
            emitComment(s);
            o << "\n";
            break;

        case Op::Even:
            o << "align " << (upper(s.mnemonic) == "EVEN" ? "2"
                              : (s.args.empty() ? "2" : trim(s.args[0])));
            emitComment(s);
            o << "\n";
            break;

        case Op::Include:
            o << "%include \"" << stripQuotes(s.args.empty() ? "" : trim(s.args[0])) << "\"";
            emitComment(s);
            o << "\n";
            break;

        case Op::End_:
            o << "; [t2nt] END";
            if (!s.args.empty()) o << " " << trim(s.args[0])
                                   << "  (entry point - set via linker or ORG)";
            emitComment(s);
            o << "\n";
            break;

        case Op::Data: {
            if (!s.label.empty()) o << safeLabel(fixLocals(s.label)) << ": ";
            else                  o << "    ";
            bool special = false;
            if (s.args.size() == 1) {
                std::string rep;
                if (emitDataArg(s.args[0], s.mnemonic, rep)) { o << rep; special = true; }
            }
            if (!special) {
                o << lower(s.mnemonic) << " ";
                for (size_t k = 0; k < s.args.size(); ++k) {
                    if (k) o << ", ";
                    o << substParams(trim(s.args[k]), ctx);
                }
            }
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::Instruction: {
            if (!s.label.empty()) o << safeLabel(fixLocals(s.label)) << ":\n";
            std::string m = upper(s.mnemonic);

            // Stray punctuation (e.g. an unmarked banner line) is not code.
            if (!m.empty() && !(std::isalpha((unsigned char)m[0]) || m[0] == '_' ||
                                m[0] == '@' || m[0] == '.' || m[0] == '%')) {
                o << "; [t2nt] " << s.raw << "\n";
                break;
            }

            // REP/LOCK prefix another instruction; the whole tail arrived as
            // a single operand, so re-split it and transform the real one.
            if ((m == "REP" || m == "REPE" || m == "REPNE" || m == "REPZ" ||
                 m == "REPNZ" || m == "LOCK") && s.args.size() == 1) {
                std::vector<Token> at = lexText(trim(s.args[0]));
                if (!at.empty() && at[0].kind == Tok::Ident) {
                    std::string innerM = at[0].text;
                    std::string rest   = renderTokens(at, 1);
                    std::vector<std::string> innerArgs;
                    if (!trim(rest).empty()) innerArgs.push_back(rest);
                    o << "    " << lower(m) << " " << lower(innerM);
                    std::string iops = operandList(innerArgs, ctx);
                    if (!iops.empty()) o << " " << iops;
                    emitComment(s);
                    o << "\n";
                    break;
                }
            }
            if (m == "PUSH" || m == "POP") {
                std::vector<std::string> regs = splitRegRun(s.args);
                if (regs.size() > 1) {          // TASM `push di si`
                    for (const std::string& r : regs)
                        o << "    " << lower(s.mnemonic) << " " << lower(r) << "\n";
                    if (!s.comment.empty()) o << "    ;" << s.comment << "\n";
                    break;
                }
            }
            o << "    " << lower(s.mnemonic);
            std::string ops = operandList(s.args, ctx);
            if (!ops.empty()) o << " " << ops;
            emitComment(s);
            o << "\n";
            break;
        }

        case Op::ReptBegin:
            o << "%rep " << (s.args.empty() ? "1" : trim(s.args[0]));
            emitComment(s);
            o << "\n";
            break;

        case Op::ReptEnd:
            o << "%endrep";
            emitComment(s);
            o << "\n";
            break;

        case Op::ModeDir:
            o << "; [t2nt] " << s.mnemonic;
            for (size_t k = 0; k < s.args.size(); ++k) o << (k ? "," : " ") << trim(s.args[k]);
            if (upper(s.mnemonic) == "LOCALS")
                o << "  (local labels @@x rewritten as .x)";
            else if (upper(s.mnemonic) == "IDEAL")
                o << "  (IDEAL mode: directive-first forms handled)";
            else
                o << "  (no NASM equivalent; dropped)";
            emitComment(s);
            o << "\n";
            break;

        default:
            o << "; [t2nt] untranslated: " << s.raw << "\n";
            break;
        }
    }

    if (sawModel && !sawSegment)
        o << "\n; [t2nt] source used .MODEL/.CODE - assemble with -f bin for a .COM\n";

    return o.str();
}

} // namespace t2nt
