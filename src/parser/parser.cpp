// t2nt parser - recognises TASM statement forms and populates the symbol table.
//
// Assembly statements have a small, fixed set of shapes:
//     [label[:]] [directive|instruction] [operands] [; comment]
// so a recursive-descent parser is overkill; what matters is classifying the
// line correctly and recording which names are DATA (see ir.cpp).

#include "../t2nt.h"
#include <cctype>

namespace t2nt {

namespace {

bool isDataDef(const std::string& s) {
    return ieq(s, "DB") || ieq(s, "DW") || ieq(s, "DD") ||
           ieq(s, "DQ") || ieq(s, "DT") || ieq(s, "DF");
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
            else if (!atEnd) out.push_back("");
            start = i + 1;
        }
    }
    return out;
}

// Strip a leading "name" that is a label, returning index of first real token.
struct Head {
    std::string label;
    bool        hadColon = false;
    size_t      idx = 0;
};

Head takeLabel(const std::vector<Token>& t) {
    Head h;
    if (t.empty()) return h;
    if (t[0].kind != Tok::Ident) return h;

    // "name:" -> definite label
    if (t.size() >= 2 && t[1].isPunct(":")) {
        // but not a segment override like "es:" used as first token
        if (!isSegReg(t[0].text)) {
            h.label = t[0].text;
            h.hadColon = true;
            h.idx = 2;
            // "name::" (public label)
            if (h.idx < t.size() && t[h.idx].isPunct(":")) h.idx++;
            return h;
        }
    }

    // "name DIRECTIVE ..." forms where name is a definition
    if (t.size() >= 2 && t[1].kind == Tok::Ident) {
        const std::string& d = t[1].text;
        if (ieq(d, "SEGMENT") || ieq(d, "ENDS") || ieq(d, "PROC") || ieq(d, "ENDP") ||
            ieq(d, "MACRO")   || ieq(d, "EQU")  || ieq(d, "LABEL") || ieq(d, "STRUC") ||
            ieq(d, "STRUCT")  || ieq(d, "GROUP")|| ieq(d, "RECORD")|| isDataDef(d)) {
            h.label = t[0].text;
            h.idx = 1;
            return h;
        }
    }
    // "name = value"
    if (t.size() >= 2 && t[1].isPunct("=")) {
        h.label = t[0].text;
        h.idx = 1;
        return h;
    }
    return h;
}

} // namespace

std::vector<Stmt> parse(const std::vector<Line>& lines, SymbolTable& syms,
                        std::vector<std::string>& diags) {
    std::vector<Stmt> prog;
    std::vector<std::string> strucStack;   // open STRUC names
    std::vector<std::string> segStack;     // open SEGMENT names
    std::vector<char>        blockStack;   // 'M' = MACRO, 'R' = REPT

    for (const Line& L : lines) {
        Stmt s;
        s.line    = L.no;
        s.comment = L.comment;
        s.raw     = L.raw;

        if (L.toks.empty()) {
            s.op = Op::Blank;
            prog.push_back(s);
            continue;
        }

        const std::vector<Token>& t = L.toks;

        // ---- leading-dot directives: .386, .model, .code ...
        if (t[0].isPunct(".") && t.size() >= 2) {
            std::string d = upper(t[1].text);
            s.mnemonic = "." + t[1].text;
            if (d == "MODEL") {
                s.op = Op::ModelDirective;
                s.args = splitArgs(t, 2);
            } else if (d == "CODE" || d == "DATA" || d == "DATA?" || d == "STACK" ||
                       d == "CONST" || d == "FARDATA" || d == "FARDATA?") {
                s.op = Op::SectionDir;
                s.args = splitArgs(t, 2);
            } else {
                // .8086 .186 .286 .386 .386p .486 .486p .586 .587 .387 ...
                s.op = Op::CpuDirective;
            }
            prog.push_back(s);
            continue;
        }

        // ---- TASM IDEAL-mode directives, written without a leading dot.
        // Three of DOS Navigator's ten modules are IDEAL mode, where the
        // directive precedes the name (`PROC _mhz FAR`) and CPU/model
        // directives lose their dot (`P8086`, `MODEL Small`, `CODESEG`).
        if (t[0].kind == Tok::Ident &&
            !(t.size() >= 2 && (t[1].isPunct(":") || t[1].isPunct("=")))) {
            std::string d0 = upper(t[0].text);
            bool handled = true;
            if (d0 == "IDEAL" || d0 == "MASM" || d0 == "JUMPS" || d0 == "NOJUMPS" ||
                d0 == "LOCALS" || d0 == "NOLOCALS" || d0 == "TITLE" || d0 == "SUBTTL" ||
                d0 == "RADIX" || d0 == "WARN" || d0 == "NOWARN" || d0 == "SMART" ||
                d0 == "NOSMART") {
                s.op = Op::ModeDir;
                s.mnemonic = d0;
                s.args = splitArgs(t, 1);
            } else if (d0 == "MODEL") {
                s.op = Op::ModelDirective;
                s.mnemonic = ".MODEL";
                s.args = splitArgs(t, 1);
            } else if (d0 == "CODESEG") {
                s.op = Op::SectionDir; s.mnemonic = ".CODE";
            } else if (d0 == "DATASEG") {
                s.op = Op::SectionDir; s.mnemonic = ".DATA";
            } else if (d0 == "UDATASEG") {
                s.op = Op::SectionDir; s.mnemonic = ".DATA?";
            } else if (d0.size() >= 2 && d0[0] == 'P' &&
                       (d0 == "P8086" || d0 == "P186" || d0 == "P286" || d0 == "P386" ||
                        d0 == "P486"  || d0 == "P586" || d0 == "P686" || d0 == "P287" ||
                        d0 == "P387"  || d0 == "P286N"|| d0 == "P386N"|| d0 == "P486N" ||
                        d0 == "P286P" || d0 == "P386P"|| d0 == "P486P"|| d0 == "P586P")) {
                s.op = Op::CpuDirective;
                s.mnemonic = "." + d0.substr(1);
            } else if (d0 == "REPT") {
                s.op = Op::ReptBegin;
                s.mnemonic = "REPT";
                s.args = splitArgs(t, 1);
                blockStack.push_back('R');
            } else {
                handled = false;
            }
            if (handled) { prog.push_back(s); continue; }
        }

        Head h = takeLabel(t);
        s.label = h.label;
        size_t i = h.idx;

        // ---- bare label line: "name:" with nothing after
        if (h.hadColon && i >= t.size()) {
            s.op = Op::LabelOnly;
            syms.add(s.label, SymKind::Code);
            prog.push_back(s);
            continue;
        }

        if (i >= t.size()) {
            // lone identifier: a macro invocation with no args, or a label
            s.op = Op::Instruction;
            s.mnemonic = t[0].text;
            s.label.clear();
            prog.push_back(s);
            continue;
        }

        const std::string kw = upper(t[i].text);

        // ---- ENDM closes whichever block is innermost (MACRO or REPT)
        if (kw == "ENDM" && !blockStack.empty()) {
            char b = blockStack.back();
            blockStack.pop_back();
            s.op = (b == 'R') ? Op::ReptEnd : Op::MacroEnd;
            s.mnemonic = "ENDM";
            prog.push_back(s);
            continue;
        }

        // In IDEAL mode the directive comes first: `PROC name FAR`.
        // Pick the name up from the following token when no label was found.
        auto idealName = [&](void) -> std::string {
            if (!s.label.empty()) return s.label;
            if (i + 1 < t.size() && t[i + 1].kind == Tok::Ident) {
                std::string cand = upper(t[i + 1].text);
                if (cand != "NEAR" && cand != "FAR" && cand != "BYTE" &&
                    cand != "WORD" && cand != "PARA" && cand != "PUBLIC")
                    return t[i + 1].text;
            }
            return std::string();
        };

        if (t[i].kind == Tok::Ident) {
            if (kw == "SEGMENT") {
                s.op = Op::SegmentBegin;
                s.mnemonic = "SEGMENT";
                s.label = idealName();
                syms.add(s.label, SymKind::SegmentName);
                segStack.push_back(s.label);
                for (size_t j = i + 1; j < t.size(); ++j) {
                    if (t[j].kind == Tok::String) { s.segClass = t[j].text; continue; }
                    std::string a = upper(t[j].text);
                    if (a == "BYTE" || a == "WORD" || a == "DWORD" || a == "PARA" ||
                        a == "PAGE" || a == "ALIGN")           s.segAlign = a;
                    else if (a == "PUBLIC" || a == "PRIVATE" || a == "COMMON" ||
                             a == "STACK"  || a == "MEMORY"  || a == "AT")
                                                               s.segCombine = a;
                    else if (a == "USE16")                     s.use16 = true;
                    else if (a == "USE32")                     s.use16 = false;
                }
                prog.push_back(s);
                continue;
            }

            if (kw == "ENDS") {
                if (s.label.empty()) s.label = idealName();
                // ENDS closes either a STRUC or a SEGMENT
                if (!strucStack.empty() &&
                    (s.label.empty() || ieq(s.label, strucStack.back().c_str()))) {
                    s.op = Op::StrucEnd;
                    s.mnemonic = "ENDS";
                    if (s.label.empty()) s.label = strucStack.back();
                    strucStack.pop_back();
                } else {
                    s.op = Op::SegmentEnd;
                    s.mnemonic = "ENDS";
                    if (!segStack.empty()) segStack.pop_back();
                }
                prog.push_back(s);
                continue;
            }

            if (kw == "PROC") {
                s.op = Op::ProcBegin;
                s.mnemonic = "PROC";
                s.label = idealName();
                for (size_t j = i + 1; j < t.size(); ++j) {
                    std::string a = upper(t[j].text);
                    if (a == "NEAR" || a == "FAR") s.procDist = a;
                }
                syms.add(s.label, SymKind::Code);
                prog.push_back(s);
                continue;
            }

            if (kw == "ENDP") {
                s.op = Op::ProcEnd;
                s.mnemonic = "ENDP";
                s.label = idealName();
                prog.push_back(s);
                continue;
            }

            if (kw == "MACRO") {
                s.op = Op::MacroBegin;
                s.mnemonic = "MACRO";
                size_t pstart = i + 1;
                if (s.label.empty()) {                 // IDEAL: MACRO name p1,p2
                    s.label = idealName();
                    if (!s.label.empty()) pstart = i + 2;
                }
                s.macroParams = splitArgs(t, pstart);
                // drop empty trailing params
                while (!s.macroParams.empty() && trim(s.macroParams.back()).empty())
                    s.macroParams.pop_back();
                syms.add(s.label, SymKind::MacroName);
                blockStack.push_back('M');
                prog.push_back(s);
                continue;
            }

            if (kw == "ENDM") {
                s.op = Op::MacroEnd;
                s.mnemonic = "ENDM";
                if (!blockStack.empty()) blockStack.pop_back();
                prog.push_back(s);
                continue;
            }

            if (kw == "STRUC" || kw == "STRUCT") {
                s.op = Op::StrucBegin;
                s.mnemonic = "STRUC";
                syms.add(s.label, SymKind::Struc);
                strucStack.push_back(s.label);
                prog.push_back(s);
                continue;
            }

            if (kw == "EQU") {
                s.op = Op::Equ;
                s.mnemonic = "EQU";
                s.args = splitArgs(t, i + 1);
                syms.add(s.label, SymKind::Equate);
                prog.push_back(s);
                continue;
            }

            if (kw == "LABEL") {
                s.op = Op::Label;
                s.mnemonic = "LABEL";
                size_t astart = i + 1;
                if (s.label.empty()) {              // IDEAL: LABEL name type
                    s.label = idealName();
                    if (!s.label.empty()) astart = i + 2;
                }
                s.args = splitArgs(t, astart);
                std::string ty = s.args.empty() ? "" : upper(trim(s.args[0]));
                // NEAR/FAR labels are code; sized labels alias data
                if (ty == "NEAR" || ty == "FAR") syms.add(s.label, SymKind::Code);
                else                             syms.add(s.label, SymKind::Data, ty);
                prog.push_back(s);
                continue;
            }

            if (kw == "PUBLIC") {
                s.op = Op::Public;
                s.mnemonic = "PUBLIC";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "EXTRN" || kw == "EXTERN" || kw == "EXTERNDEF") {
                s.op = Op::Extern;
                s.mnemonic = "EXTRN";
                s.args = splitArgs(t, i + 1);
                for (const std::string& a : s.args) {
                    // "name : word"
                    std::vector<Token> at = lexText(a);
                    if (at.empty()) continue;
                    std::string nm = at[0].text;
                    std::string ty;
                    if (at.size() >= 3 && at[1].isPunct(":")) ty = upper(at[2].text);
                    if (ty == "NEAR" || ty == "FAR" || ty == "PROC")
                        syms.add(nm, SymKind::Code);
                    else
                        syms.add(nm, SymKind::Extern, ty);
                }
                prog.push_back(s);
                continue;
            }

            if (kw == "ASSUME") {
                s.op = Op::Assume;
                s.mnemonic = "ASSUME";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "GROUP") {
                s.op = Op::GroupDir;
                s.mnemonic = "GROUP";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "ORG") {
                s.op = Op::Org;
                s.mnemonic = "ORG";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "EVEN" || kw == "ALIGN") {
                s.op = Op::Even;
                s.mnemonic = kw;
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "END") {
                s.op = Op::End_;
                s.mnemonic = "END";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "INCLUDE") {
                s.op = Op::Include;
                s.mnemonic = "INCLUDE";
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }

            if (kw == "IF" || kw == "IFE" || kw == "IFDEF" || kw == "IFNDEF" ||
                kw == "IFB" || kw == "IFNB" || kw == "IF1" || kw == "IF2" ||
                kw == "IFIDN" || kw == "IFDIF") {
                s.op = Op::IfDir;
                s.mnemonic = kw;
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }
            if (kw == "ELSE" || kw == "ELSEIF") {
                s.op = Op::ElseDir;
                s.mnemonic = kw;
                s.args = splitArgs(t, i + 1);
                prog.push_back(s);
                continue;
            }
            if (kw == "ENDIF") {
                s.op = Op::EndifDir;
                s.mnemonic = "ENDIF";
                prog.push_back(s);
                continue;
            }

            if (isDataDef(t[i].text)) {
                s.op = Op::Data;
                s.mnemonic = upper(t[i].text);
                s.args = splitArgs(t, i + 1);
                if (!s.label.empty()) {
                    std::string sz = s.mnemonic == "DB" ? "BYTE" :
                                     s.mnemonic == "DW" ? "WORD" :
                                     s.mnemonic == "DD" ? "DWORD" :
                                     s.mnemonic == "DQ" ? "QWORD" : "TBYTE";
                    // inside a STRUC these are field names, not globals
                    syms.add(s.label, strucStack.empty() ? SymKind::Data : SymKind::Unknown, sz);
                }
                prog.push_back(s);
                continue;
            }
        }

        // ---- "name = value"
        if (t[i].isPunct("=")) {
            s.op = Op::Assign;
            s.mnemonic = "=";
            s.args = splitArgs(t, i + 1);
            syms.add(s.label, SymKind::Equate);
            prog.push_back(s);
            continue;
        }

        // ---- anything else is an instruction or a macro call
        s.op = Op::Instruction;
        s.mnemonic = t[i].text;
        s.args = splitArgs(t, i + 1);
        if (h.hadColon) syms.add(s.label, SymKind::Code);
        else if (!s.label.empty()) {
            // label glued to an instruction without a colon
            syms.add(s.label, SymKind::Code);
        }
        if (!isInstruction(s.mnemonic) && !syms.isKnown(s.mnemonic)) {
            diags.push_back("line " + std::to_string(L.no) + ": unknown mnemonic '" +
                            s.mnemonic + "' - emitted verbatim (macro call?)");
        }
        prog.push_back(s);
    }

    if (!strucStack.empty())
        diags.push_back("unterminated STRUC: " + strucStack.back());
    if (!segStack.empty())
        diags.push_back("unterminated SEGMENT: " + segStack.back());

    return prog;
}

} // namespace t2nt
