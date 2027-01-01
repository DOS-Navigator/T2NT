// t2nt macro and label-scope passes.
//
// A TASM macro is text: `mov ax, x` in a body means a memory read when x is
// called with a variable and an immediate when x is called with a number.
// A NASM %macro is translated once, before its arguments are known. So a
// macro stays a %macro only where that cannot matter - plain operands, called
// with numbers and registers - and is expanded right here everywhere else.

#include "../t2nt.h"
#include <cctype>

namespace t2nt {

namespace {

typedef std::map<std::string, std::string> TextMap;      // upper(name) -> text

bool isSegPrefix(const Token& t) {
    return t.kind == Tok::Ident && isSegReg(t.text);
}

// Index of the directive or instruction, after an optional `label:`.
size_t mnemonicIndex(const std::vector<Token>& t) {
    if (t.size() >= 2 && t[0].kind == Tok::Ident && t[1].isPunct(":") && !isSegPrefix(t[0])) {
        size_t i = 2;
        if (i < t.size() && t[i].isPunct(":")) ++i;
        return i;
    }
    return 0;
}

bool opensBlock(const std::vector<Token>& t) {
    size_t i = mnemonicIndex(t);
    if (i >= t.size()) return false;
    if (t[i].is("REPT") || t[i].is("IRP") || t[i].is("IRPC") || t[i].is("WHILE") ||
        t[i].is("MACRO")) return true;
    return i + 1 < t.size() && t[i + 1].is("MACRO");
}

Line refusal(const Line& at, const std::string& why) {
    Line L;
    L.no  = at.no;
    L.raw = at.raw;
    Token a; a.kind = Tok::Ident;  a.text = "__T2NT_REFUSED__";
    Token b; b.kind = Tok::Angle;  b.text = why;
    L.toks = { a, b };
    return L;
}

Line relex(const Line& from, const std::string& raw) {
    Line L;
    L.no   = from.no;
    L.raw  = raw;
    L.toks = lexText(raw);
    // find the comment the way the lexer does: first ';' after the last token
    size_t at = raw.size();
    char q = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (q) { if (raw[i] == q) q = 0; }
        else if (raw[i] == '\'' || raw[i] == '"') q = raw[i];
        else if (raw[i] == ';') { at = i; break; }
    }
    if (at < raw.size()) { L.hasComment = true; L.comment = raw.substr(at + 1); }
    return L;
}

// Replace names in a source line. Inside quotes TASM substitutes only next to
// an `&`, which also glues the text to its neighbours and disappears.
std::string substitute(const std::string& raw, const TextMap& map, bool macroText) {
    auto start = [](char c) { return std::isalpha((unsigned char)c) || c == '_' || c == '@' ||
                                     c == '$' || c == '?'; };
    auto cont  = [&](char c) { return start(c) || std::isdigit((unsigned char)c); };
    std::string out;
    char q = 0;
    size_t i = 0, n = raw.size();
    while (i < n) {
        char c = raw[i];
        if (!q && c == ';') {
            if (macroText && i + 1 < n && raw[i + 1] == ';') break;    // ;; stays in the macro
            out += raw.substr(i);
            break;
        }
        if (start(c)) {
            size_t j = i;
            while (j < n && cont(raw[j])) ++j;
            std::string word = raw.substr(i, j - i);
            auto it = map.find(upper(word));
            bool before = !out.empty() && out.back() == '&';
            bool after  = j < n && raw[j] == '&';
            if (it != map.end() && (!q || (macroText && (before || after)))) {
                if (macroText && before) out.pop_back();
                out += it->second;
                i = (macroText && after) ? j + 1 : j;
            } else {
                out += word;
                i = j;
            }
            continue;
        }
        if (std::isdigit((unsigned char)c)) {             // 0ffh is one token
            while (i < n && std::isalnum((unsigned char)raw[i])) out += raw[i++];
            continue;
        }
        if (q) { if (c == q) q = 0; }
        else if (c == '\'' || c == '"') q = c;
        out += c;
        ++i;
    }
    return out;
}

struct Macro {
    std::string              name;
    std::vector<std::string> params;      // upper case
    std::vector<std::string> defaults;
    bool                     rest = false;      // last parameter takes what is left
    bool                     special = false;   // defaults, REQ ...
    std::vector<Line>        body;
    std::set<std::string>    locals;      // upper case
    bool                     expandOnly = false;
    std::set<std::string>    calls;       // macros its body uses
};

class Expander {
public:
    Expander(const std::vector<Line>& in, std::vector<std::string>& d) : src(in), diags(d) {}

    std::vector<Line> run() {
        collect();
        // The ASSUME state a %macro is used under is known only after one
        // pass, and a conflict found late can turn it into an expanded one.
        for (int round = 0; round < 32; ++round) {
            changed = false;
            out.clear(); notes.clear(); current.clear(); assume.clear();
            textEqu.clear();
            counter = 0;
            process(src, 0);
            if (!changed || runaway) break;
        }
        for (const std::string& n : notes) diags.push_back(n);
        return out;
    }

private:
    const std::vector<Line>&     src;
    std::vector<std::string>&    diags;
    std::vector<std::string>     notes;
    std::vector<Line>            out;
    std::map<std::string, Macro> all, current;
    std::map<std::string, std::string> states;
    std::set<std::string>        numeric;
    TextMap                      textEqu, assume;
    int                          counter = 0;
    bool                         changed = false, runaway = false;

    // ---- definitions

    static bool isDefinition(const std::vector<Token>& t) {
        return !t.empty() && (t[0].is("MACRO") || (t.size() > 1 && t[1].is("MACRO")));
    }

    // Lines from `i` (a definition) up to its ENDM; returns the ENDM index.
    static size_t findEnd(const std::vector<Line>& L, size_t i) {
        int depth = 1;
        for (size_t j = i + 1; j < L.size(); ++j) {
            if (L[j].verbatim || L[j].toks.empty()) continue;
            if (opensBlock(L[j].toks)) ++depth;
            else if (L[j].toks[0].is("ENDM") && --depth == 0) return j;
        }
        return L.size();
    }

    Macro readMacro(const std::vector<Line>& L, size_t i, size_t end) {
        Macro m;
        const std::vector<Token>& t = L[i].toks;
        size_t p = 2;
        m.name = t[0].is("MACRO") ? (t.size() > 1 ? t[1].text : "") : t[0].text;
        for (const std::string& a : splitArgs(t, p)) {
            std::vector<Token> at = lexText(a);
            if (at.empty()) continue;
            m.params.push_back(upper(at[0].text));
            m.defaults.push_back("");
            if (at.size() > 2 && at[1].isPunct(":")) {
                m.special = true;
                if (at[2].is("VARARG") || at[2].is("REST")) m.rest = true;
                else if (at[2].isPunct("=") && at.size() > 3)
                    m.defaults.back() = at[3].kind == Tok::Angle ? at[3].text : at[3].text;
            }
        }
        for (size_t j = i + 1; j < end; ++j) {
            const std::vector<Token>& b = L[j].toks;
            if (!b.empty() && b[0].is("LOCAL"))
                for (size_t k = 1; k < b.size(); ++k)
                    if (b[k].kind == Tok::Ident) m.locals.insert(upper(b[k].text));
            m.body.push_back(L[j]);
        }
        return m;
    }

    // Can this macro be a NASM %macro at all?
    bool needsExpansion(const Macro& m) {
        if (m.special) return true;
        std::set<std::string> par(m.params.begin(), m.params.end());
        for (const Line& L : m.body) {
            const std::vector<Token>& t = L.toks;
            if (L.verbatim || t.empty()) continue;
            if (isDefinition(t)) return true;
            size_t i = mnemonicIndex(t);
            if (i && (par.count(upper(t[0].text)))) return true;
            if (i >= t.size()) continue;
            std::string kw = upper(t[i].text);
            if (par.count(kw)) return true;
            if (kw == "LOCAL" || kw == "ENDM" || kw == "ELSE" || kw == "ENDIF") continue;
            if (kw == "RET" || kw == "IRP" || kw == "IRPC" || kw == "EXITM" || kw == "WHILE" ||
                kw == "PROC" || kw == "ENDP" || kw == "SEGMENT" || kw == "ENDS" ||
                kw == "ASSUME" || kw == "INCLUDE" || kw == "ARG" || kw == "USES" ||
                kw == "IFIDN" || kw == "IFIDNI" || kw == "IFDIF" || kw == "IFDIFI")
                return true;
            bool uses = false;
            for (size_t k = 0; k < t.size(); ++k) {
                const Token& x = t[k];
                if (x.isPunct("&")) return true;
                if (x.kind == Tok::Ident && x.text.compare(0, 2, "@@") == 0) return true;
                if (x.kind == Tok::String && x.text.find('&') != std::string::npos) return true;
                if (x.kind != Tok::Ident || !par.count(upper(x.text))) continue;
                uses = true;
                if (k + 1 < t.size() && (t[k + 1].is("PTR") || t[k + 1].isPunct("."))) return true;
                if (k > 0 && (t[k - 1].is("PTR") || t[k - 1].isPunct("."))) return true;
            }
            if (!i && t.size() > 1 && dataSize(t[1].text) && par.count(upper(t[0].text)))
                return true;
            if (kw == "IFB" || kw == "IFNB") {
                // only the plain `IFNB <param>` has a %ifnempty equivalent
                if (t.size() != i + 2 || t[i + 1].kind != Tok::Angle ||
                    !par.count(upper(trim(t[i + 1].text)))) return true;
                continue;
            }
            if (uses && !isInstruction(kw) && !dataSize(kw) && !all.count(kw)) return true;
            if (all.count(kw) && !plainArgs(t, i + 1, par)) return true;
        }
        return false;
    }

    void collect() {
        // names that stand for plain numbers
        std::map<std::string, std::vector<Token>> equ;
        for (const Line& L : src) {
            const std::vector<Token>& t = L.toks;
            if (L.verbatim || t.size() < 3 || t[0].kind != Tok::Ident) continue;
            if (!t[1].isPunct("=") && !t[1].is("EQU")) continue;
            std::vector<Token>& v = equ[upper(t[0].text)];
            v.insert(v.end(), t.begin() + 2, t.end());
        }
        for (auto& e : equ) numeric.insert(e.first);
        for (bool again = true; again; ) {
            again = false;
            for (auto& e : equ)
                if (numeric.count(e.first) && !plain(e.second, 0, e.second.size(), {})) {
                    numeric.erase(e.first);
                    again = true;
                }
        }

        for (size_t i = 0; i < src.size(); ++i) {
            if (src[i].verbatim || !isDefinition(src[i].toks)) continue;
            size_t end = findEnd(src, i);
            Macro m = readMacro(src, i, end);
            std::string key = upper(m.name);
            bool twice = all.count(key) != 0;
            all[key] = m;
            all[key].expandOnly = twice;
            i = end;
        }
        for (auto& m : all) {
            for (const Line& L : m.second.body) {
                size_t i = mnemonicIndex(L.toks);
                if (i < L.toks.size() && all.count(upper(L.toks[i].text)))
                    m.second.calls.insert(upper(L.toks[i].text));
            }
            if (needsExpansion(m.second)) m.second.expandOnly = true;
        }
        // a macro that reaches itself ends by its IFs, which only expansion follows
        for (auto& m : all) {
            std::set<std::string> seen;
            std::vector<std::string> todo(m.second.calls.begin(), m.second.calls.end());
            while (!todo.empty()) {
                std::string c = todo.back();
                todo.pop_back();
                if (c == m.first) m.second.expandOnly = true;
                if (seen.insert(c).second)
                    todo.insert(todo.end(), all[c].calls.begin(), all[c].calls.end());
            }
        }
        for (bool again = true; again; ) {
            again = false;
            for (auto& m : all)
                if (!m.second.expandOnly)
                    for (const std::string& c : m.second.calls)
                        if (all[c].expandOnly) { m.second.expandOnly = true; again = true; }
        }
    }

    // ---- arguments

    // Numbers, registers and operators mean the same in TASM and NASM text.
    bool plain(const std::vector<Token>& t, size_t from, size_t to,
               const std::set<std::string>& outer) const {
        for (size_t i = from; i < to; ++i) {
            if (t[i].kind == Tok::Number) continue;
            if (t[i].kind == Tok::String && t[i].text.size() == 3) continue;
            if (t[i].kind == Tok::Punct) {
                char c = t[i].text[0];
                if (c == '+' || c == '-' || c == '*' || c == '(' || c == ')') continue;
                return false;
            }
            if (t[i].kind == Tok::Ident) {
                std::string u = upper(t[i].text);
                if (outer.count(u) || numeric.count(u)) continue;
                if (isRegister(u) && u != "ST") continue;
            }
            return false;
        }
        return true;
    }

    bool plainArgs(const std::vector<Token>& t, size_t from,
                   const std::set<std::string>& outer) const {
        size_t a = from;
        for (size_t i = from; i <= t.size(); ++i)
            if (i == t.size() || t[i].isPunct(",")) {
                // `1+2` is text to TASM: inside `x*3` it is not (1+2)*3
                if (i > a + 1 || !plain(t, a, i, outer)) return false;
                a = i + 1;
            }
        return true;
    }

    std::string stateText() const {
        std::string s;
        for (auto& a : assume) s += a.first + "=" + a.second + ";";
        return s;
    }

    // A kept macro is translated under one ASSUME state; note it, and say
    // whether this use agrees with the earlier ones.
    bool agree(const std::string& key, const std::string& state) {
        auto it = states.find(key);
        if (it == states.end()) {
            states[key] = state;
            changed = true;
        } else if (it->second != state) {
            return false;
        }
        for (const std::string& c : all[key].calls)
            if (!agree(c, state) && !all[c].expandOnly) {
                all[c].expandOnly = all[key].expandOnly = true;
                changed = true;
            }
        return true;
    }

    // ---- the pass itself

    void comment(const Line& L, const std::string& text) {
        Line c;
        c.no = L.no;
        c.raw = text;
        c.verbatim = true;
        out.push_back(c);
    }

    void expand(const Line& call, size_t i, const Macro& m, int depth) {
        if (i > 0) {                                  // keep `label:` of the call
            Line lab = relex(call, renderTokens(call.toks, 0, i));
            out.push_back(lab);
        }
        comment(call, " [t2nt] expanded: " + renderTokens(call.toks, i));
        if (runaway) return;
        if (depth > 60 || counter > 20000) {
            out.push_back(refusal(call, "macro " + m.name + " expands without end"));
            runaway = true;
            return;
        }
        std::vector<std::string> args = splitArgs(call.toks, i + 1);
        TextMap map;
        for (size_t k = 0; k < m.params.size(); ++k) {
            std::string a = k < args.size() ? trim(args[k]) : "";
            if (m.rest && k + 1 == m.params.size())
                for (size_t r = k + 1; r < args.size(); ++r) a += "," + args[r];
            if (a.size() >= 2 && a.front() == '<' && a.back() == '>') a = a.substr(1, a.size() - 2);
            if (!a.empty() && a[0] == '%') {
                out.push_back(refusal(call, "% macro argument"));
                return;
            }
            map[m.params[k]] = a.empty() ? m.defaults[k] : a;
        }
        ++counter;
        for (const std::string& l : m.locals)
            map[l] = "??m" + std::to_string(counter) + "_" + lower(l);

        std::vector<Line> body;
        for (const Line& L : m.body) {
            if (!L.toks.empty() && L.toks[0].is("LOCAL")) continue;
            Line x = L.verbatim ? L : relex(L, substitute(L.raw, map, true));
            x.no = call.no;
            body.push_back(x);
        }
        process(body, depth + 1);
    }

    void repeat(const std::vector<Line>& L, size_t i, size_t end, int depth) {
        const std::vector<Token>& t = L[i].toks;
        size_t k = mnemonicIndex(t);
        bool chars = t[k].is("IRPC");
        std::vector<std::string> args = splitArgs(t, k + 1), items;
        if (args.size() < 2) { out.push_back(refusal(L[i], "IRP without a list")); return; }
        std::string list = trim(args[1]);
        if (list.size() >= 2 && list.front() == '<') list = list.substr(1, list.size() - 2);
        if (chars) for (char c : list) items.push_back(std::string(1, c));
        else       items = splitList(list);
        comment(L[i], " [t2nt] expanded: " + renderTokens(t));
        for (const std::string& item : items) {
            TextMap map;
            map[upper(trim(args[0]))] = trim(item);
            std::vector<Line> body;
            for (size_t j = i + 1; j < end; ++j)
                body.push_back(L[j].verbatim ? L[j] : relex(L[j], substitute(L[j].raw, map, true)));
            process(body, depth + 1);
        }
    }

    void process(const std::vector<Line>& in, int depth) {
        for (size_t idx = 0; idx < in.size(); ++idx) {
            Line L = in[idx];
            if (L.verbatim || L.toks.empty()) { out.push_back(L); continue; }

            if (!textEqu.empty() && !L.toks[0].is("IFDEF") && !L.toks[0].is("IFNDEF")) {
                std::string r = substitute(L.raw, textEqu, false);
                if (r != L.raw) L = relex(L, r);
                if (L.toks.empty()) { out.push_back(L); continue; }
            }
            const std::vector<Token> t = L.toks;
            size_t i = mnemonicIndex(t);

            if (isDefinition(t)) {
                size_t end = findEnd(in, idx);
                Macro m = readMacro(in, idx, end);
                std::string key = upper(m.name);
                m.expandOnly = all.count(key) ? all[key].expandOnly : true;
                if (!all.count(key)) { all[key] = m; changed = true; }
                current[key] = m;
                if (m.expandOnly) {
                    comment(L, " [t2nt] macro " + m.name + ", expanded where it is used:");
                    for (size_t j = idx; j <= end && j < in.size(); ++j) comment(in[j], "   " + in[j].raw);
                } else {
                    L.assume = states.count(key) ? states[key] : "?";      // never used
                    out.push_back(L);
                    for (size_t j = idx + 1; j <= end && j < in.size(); ++j) out.push_back(in[j]);
                }
                idx = end;
                continue;
            }

            if (i < t.size() && (t[i].is("IRP") || t[i].is("IRPC"))) {
                size_t end = findEnd(in, idx);
                repeat(in, idx, end, depth);
                idx = end;
                continue;
            }

            if (t.size() == 3 && t[1].is("EQU") && t[2].kind == Tok::Angle) {
                textEqu[upper(t[0].text)] = t[2].text;
                out.push_back(L);
                continue;
            }

            if (t[0].is("ASSUME"))      assume = parseAssume(splitArgs(t, 1), assume);
            else if (t[0].is("MODEL") || (t.size() > 1 && t[0].isPunct(".") && t[1].is("MODEL")))
                assume = { { "MODEL", "" } };

            auto m = i < t.size() && t[i].kind == Tok::Ident ? current.find(upper(t[i].text))
                                                             : current.end();
            if (m == current.end()) { out.push_back(L); continue; }

            size_t given = splitArgs(t, i + 1).size();
            if (!m->second.expandOnly && given <= m->second.params.size() &&
                plainArgs(t, i + 1, {}) && agree(m->first, stateText()))
                out.push_back(L);
            else
                expand(L, i, m->second, depth);
        }
    }
};

} // namespace

std::vector<Line> expandMacros(const std::vector<Line>& lines, std::vector<std::string>& diags) {
    return Expander(lines, diags).run();
}

std::map<std::string, std::string> parseAssume(const std::vector<std::string>& args,
                                               std::map<std::string, std::string> state) {
    for (const std::string& a : args) {
        std::vector<Token> t = lexText(a);
        if (t.size() == 1 && t[0].is("NOTHING")) { state.clear(); continue; }
        if (t.size() < 3 || !isSegReg(t[0].text) || !t[1].isPunct(":")) continue;
        size_t v = t[2].is("SEG") ? 3 : 2;
        if (v >= t.size()) continue;
        if (t[v].is("NOTHING")) state[upper(t[0].text)] = "NOTHING";
        else                    state[upper(t[0].text)] = upper(t[v].text);
    }
    return state;
}

// --------------------------------------------------------------- local labels

bool isLocalName(const std::string& s) {
    return s.size() > 3 && (s.compare(0, 2, "@@") == 0) && std::isdigit((unsigned char)s[2]) &&
           s.find('$') != std::string::npos;
}

// With LOCALS in force (always in IDEAL mode) a name starting with @@ belongs
// to the stretch between two ordinary labels, or to its PROC. NASM's own local
// labels hang off the last ordinary label of any kind - also one in front of
// data - so `.x` is used only where both views agree; elsewhere the label gets
// a full name of NASM's `..@` form, which does not disturb local labels.
void scopeLocals(std::vector<Line>& lines, SymbolTable& syms, std::vector<std::string>& diags) {
    struct Use { size_t line, tok; int scope, proc, base; bool def; std::string owner; };
    std::map<std::string, std::vector<Use>> uses;              // upper name -> uses
    std::vector<int> procs(1, 0);
    std::vector<std::string> owners(1, "");
    int scope = 0, proc = 0, base = 0, procCount = 0, radix = 10;
    bool on = false, inMacro = false;
    std::string prefix = "@@", owner;

    std::set<std::string> macros, strucs;
    for (const Line& L : lines) {
        const std::vector<Token>& t = L.toks;
        if (L.verbatim || t.size() < 2) continue;
        if (t[0].is("MACRO")) macros.insert(upper(t[1].text));
        if (t[1].is("MACRO")) macros.insert(upper(t[0].text));
        if (t[0].is("STRUC") || t[0].is("STRUCT")) strucs.insert(upper(t[1].text));
        if (t[1].is("STRUC") || t[1].is("STRUCT")) strucs.insert(upper(t[0].text));
    }

    for (size_t n = 0; n < lines.size(); ++n) {
        Line& L = lines[n];
        std::vector<Token>& t = L.toks;
        if (L.verbatim || t.empty()) continue;

        size_t d = (t[0].isPunct(".") && t.size() > 1) ? 1 : 0;
        if (t[d].is("IDEAL"))         on = true;
        else if (t[d].is("MASM"))     on = false;
        else if (t[d].is("NOLOCALS")) on = false;
        else if (t[d].is("LOCALS")) {
            on = true;
            if (t.size() > d + 1) prefix = t[d + 1].text;
            continue;
        } else if (t[d].is("RADIX") && t.size() > d + 1) {
            radix = std::atoi(t[d + 1].text.c_str());
            if (radix != 2 && radix != 8 && radix != 10 && radix != 16) {
                diags.push_back("line " + std::to_string(L.no) + ": RADIX not understood");
                radix = 10;
            }
            continue;
        }

        if (radix != 10)
            for (Token& x : t)
                if (x.kind == Tok::Number && std::isxdigit((unsigned char)x.text.back()) &&
                    x.text.find('.') == std::string::npos)
                    x.text = radix == 16 ? "0" + x.text + "h" : x.text + (radix == 8 ? "o" : "b");

        if (t[0].is("MACRO") || (t.size() > 1 && t[1].is("MACRO"))) inMacro = true;

        auto isLocal = [&](const Token& x) {
            return x.kind == Tok::Ident && on && x.text.size() > prefix.size() &&
                   upper(x.text).compare(0, prefix.size(), upper(prefix)) == 0;
        };
        auto generated = [](const Token& x) {
            return x.kind == Tok::Ident && x.text.compare(0, 3, "??m") == 0;
        };
        for (const Token& x : t)
            if (generated(x)) syms.localNames[upper(x.text)] = "..@" + x.text.substr(2);

        // names this line defines
        static const char* defs[] = { "PROC", "LABEL", "EQU", "STRUC", "STRUCT", "SEGMENT",
                                      "GROUP", "RECORD", nullptr };
        size_t name = t.size();                 // token that is being defined
        bool colon = t.size() > 1 && t[1].isPunct(":") && !isSegPrefix(t[0]);
        bool isProc = t[0].is("PROC") || (t.size() > 1 && t[1].is("PROC"));
        if (colon || (t.size() > 1 && (t[1].isPunct("=") || dataSize(t[1].text)))) name = 0;
        for (int k = 0; defs[k]; ++k) {
            if (t.size() > 1 && t[1].is(defs[k])) name = 0;
            else if (t[0].is(defs[k]) && t.size() > 1) name = 1;
        }
        if (t.size() > 1 && t[0].kind == Tok::Ident && t[1].kind == Tok::Ident &&
            strucs.count(upper(t[1].text))) name = 0;

        bool ordinary = name < t.size() && !isLocal(t[name]) && !generated(t[name]);
        if (ordinary && !inMacro) ++base;
        if (ordinary && (colon || isProc) && !inMacro) {
            ++scope;
            owner = t[name].text;
            if (isProc) {
                proc = ++procCount;
                procs.push_back(proc);
                owners.push_back(owner);
            }
        }
        for (size_t k = 0; k < t.size(); ++k)
            if (isLocal(t[k]))
                uses[upper(t[k].text)].push_back({ n, k, scope, proc, base, k == name, owner });

        if (t[0].is("ENDP") || (t.size() > 1 && t[1].is("ENDP"))) {
            if (procs.size() > 1) { procs.pop_back(); owners.pop_back(); }
            proc  = procs.back();
            owner = owners.back();
            ++scope;
        }
        // a %macro may define ordinary labels of its own
        size_t m = mnemonicIndex(t);
        if (m < t.size() && macros.count(upper(t[m].text))) ++base;
        if (t[0].is("ENDM")) inMacro = false;
    }

    std::set<std::string> taken;
    for (auto& u : uses) {
        // which definition does each use mean?
        std::map<int, std::vector<size_t>> byScope;           // defining scope -> uses
        std::vector<Use>& all = u.second;
        for (size_t i = 0; i < all.size(); ++i) {
            const Use& x = all[i];
            int found = -1, count = 0;
            for (const Use& y : all) if (y.def && y.scope == x.scope) found = y.scope;
            if (found < 0) {
                std::set<int> near;
                for (const Use& y : all) if (y.def && y.proc == x.proc) near.insert(y.scope);
                count = (int)near.size();
                if (count == 1) found = *near.begin();
            }
            const Line& L = lines[x.line];
            if (found < 0) {
                diags.push_back("line " + std::to_string(L.no) + ": local label " +
                                L.toks[x.tok].text + (count ? " is ambiguous" : " is not defined"));
                found = -2 - (int)i;
            }
            byScope[found].push_back(i);
        }
        for (auto& s : byScope) {
            bool dotted = true;
            const Use* def = nullptr;
            for (size_t i : s.second) {
                if (all[i].base != all[s.second[0]].base) dotted = false;
                if (all[i].def && !def) def = &all[i];
            }
            const Use& first = def ? *def : all[s.second[0]];
            std::string plain = lines[first.line].toks[first.tok].text.substr(prefix.size());
            std::string id = "@@" + std::to_string(s.first < 0 ? 900000 - s.first : s.first) +
                             "$" + plain;
            std::string out = "." + plain;
            if (!dotted) {
                out = "..@" + first.owner + "." + plain;
                if (!taken.insert(upper(out)).second) {
                    out += "_" + std::to_string(first.scope);
                    taken.insert(upper(out));
                }
            }
            syms.localNames[upper(id)] = out;
            for (size_t i : s.second) lines[all[i].line].toks[all[i].tok].text = id;
        }
    }
}

} // namespace t2nt
