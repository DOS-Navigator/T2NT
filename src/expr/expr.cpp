// t2nt expression evaluator.
//
// A TASM operand is an expression with a type. `v[bx]+2`, `es:word ptr [di]`,
// `(DWORD PTR [BP+14])` behind an EQU and `[si].field` all have to end up as
// one NASM operand, and what they mean - value or contents, and of what size -
// follows from the symbols in them. So they are evaluated, not rewritten.
//
// Operators bind differently in the two languages (`1 shl 2 + 1` is 5 in TASM
// and 8 in NASM), so results carry NASM's precedence and get parentheses
// where the grouping would otherwise change.

#include "../t2nt.h"
#include <cctype>

namespace t2nt {

// NASM precedence, loosest first
enum { P_OR = 1, P_XOR, P_AND, P_SHIFT, P_ADD, P_MUL, P_UNARY, P_ATOM = 9 };

std::string decodeString(const std::string& s) {
    std::string out;
    if (s.size() < 2) return out;
    char q = s[0];
    size_t end = s.back() == q ? s.size() - 1 : s.size();
    for (size_t i = 1; i < end; ++i) {
        out += s[i];
        if (s[i] == q && i + 1 < end && s[i + 1] == q) ++i;
    }
    return out;
}

std::string quoteBytes(const std::string& b) {
    if (b.find('\'') == std::string::npos) return "'" + b + "'";
    if (b.find('"') == std::string::npos)  return "\"" + b + "\"";
    std::string out, run;
    for (char c : b) {
        if (c == '\'') {
            if (!run.empty()) out += (out.empty() ? "'" : ",'") + run + "'";
            run.clear();
            out += out.empty() ? "\"'\"" : ",\"'\"";
        } else run += c;
    }
    if (!run.empty()) out += (out.empty() ? "'" : ",'") + run + "'";
    return out;
}

namespace {

struct Fail { std::string why; };

class Eval {
public:
    Eval(const std::string& s, const EvalCtx& c, int d) : t(lexText(s)), ctx(c), depth(d) {}

    Val all() {
        if (t.empty()) throw Fail{"empty operand"};
        Val v = orExpr();
        if (i != t.size()) throw Fail{"cannot read '" + renderTokens(t, i) + "'"};
        return v;
    }

private:
    std::vector<Token> t;
    const EvalCtx&     ctx;
    int                depth;
    size_t             i = 0;

    bool at(const char* w) const  { return i < t.size() && t[i].is(w); }
    bool atP(const char* p) const { return i < t.size() && t[i].isPunct(p); }

    static std::string paren(const Val& v, int need) {
        std::string s = v.text.empty() ? "0" : v.text;
        return v.prec < need ? "(" + s + ")" : s;
    }

    static void plainOnly(const Val& v, const char* op) {
        if (!v.reg.empty() || !v.regs.empty() || v.mem || !v.sreg.empty())
            throw Fail{std::string("operator ") + op + " on a register or memory operand"};
    }

    static Val number(const std::string& text, int prec) {
        Val v;
        v.text = text;
        v.prec = prec;
        return v;
    }

    // Both sides must be numbers; combine them with a NASM operator.
    static Val arith(const Val& a, const Val& b, const char* tasm, const char* op, int prec) {
        plainOnly(a, tasm);
        plainOnly(b, tasm);
        Val v = number(paren(a, prec) + op + paren(b, prec + 1), prec);
        v.opaque = a.opaque || b.opaque;
        return v;
    }

    // ---- TASM grammar, loosest binding first

    Val orExpr() {
        Val v = andExpr();
        while (at("OR") || at("XOR")) {
            bool x = at("XOR");
            ++i;
            v = arith(v, andExpr(), x ? "XOR" : "OR", x ? " ^ " : " | ", x ? P_XOR : P_OR);
        }
        return v;
    }

    Val andExpr() {
        Val v = notExpr();
        while (at("AND")) { ++i; v = arith(v, notExpr(), "AND", " & ", P_AND); }
        return v;
    }

    Val notExpr() {
        if (!at("NOT")) return relExpr();
        ++i;
        Val v = notExpr();
        plainOnly(v, "NOT");
        return number("~" + paren(v, P_UNARY), P_UNARY);
    }

    Val relExpr() {
        Val v = addExpr();
        static const char* ops[][2] = { { "EQ", "==" }, { "NE", "!=" }, { "LT", "<" },
                                        { "LE", "<=" }, { "GT", ">" },  { "GE", ">=" } };
        for (bool again = true; again; ) {
            again = false;
            for (auto& o : ops)
                if (at(o[0])) {
                    ++i;
                    Val r = addExpr();
                    // true is -1 in TASM and 1 in NASM
                    v = arith(v, r, o[0], o[1], P_MUL);
                    v.text = "-(" + v.text + ")";
                    v.prec = P_UNARY;
                    again = true;
                }
        }
        return v;
    }

    Val addExpr() {
        Val v = mulExpr();
        while (atP("+") || atP("-")) {
            bool minus = atP("-");
            ++i;
            v = add(v, mulExpr(), minus);
        }
        return v;
    }

    Val mulExpr() {
        Val v = unary();
        for (;;) {
            if (atP("*")) {
                ++i;
                Val r = unary();
                if (!v.reg.empty() || !r.reg.empty()) {          // scaled index
                    const Val& reg = v.reg.empty() ? r : v;
                    const Val& num = v.reg.empty() ? v : r;
                    plainOnly(num, "*");
                    Val s;
                    s.regs.push_back(reg.reg + "*" + paren(num, P_ATOM));
                    v = s;
                } else v = arith(v, r, "*", "*", P_MUL);
            }
            else if (atP("/"))  { ++i; v = arith(v, unary(), "/", "//", P_MUL); }
            else if (at("MOD")) { ++i; v = arith(v, unary(), "MOD", " %% ", P_MUL); }
            else if (at("SHL")) { ++i; v = arith(v, unary(), "SHL", "<<", P_SHIFT); }
            else if (at("SHR")) { ++i; v = arith(v, unary(), "SHR", ">>", P_SHIFT); }
            else return v;
        }
    }

    Val unary() {
        if (atP("+")) { ++i; return unary(); }
        if (atP("-")) {
            ++i;
            Val v = unary();
            plainOnly(v, "-");
            return number("-" + paren(v, P_UNARY + 1), P_UNARY);
        }
        if (at("HIGH")) { ++i; return number("((" + half("HIGH") + ")>>8&0FFh)", P_ATOM); }
        if (at("LOW"))  { ++i; return number("((" + half("LOW") + ")&0FFh)", P_ATOM); }
        return ptrExpr();
    }

    std::string half(const char* op) {
        if (i < t.size() && (typeSize(t[i].text) > 0))
            throw Fail{std::string(op) + " with a type"};
        Val v = unary();
        plainOnly(v, op);
        return v.text;
    }

    bool startsOperand(size_t k) const {
        if (k >= t.size()) return false;
        if (t[k].kind == Tok::Punct) return t[k].text == "[" || t[k].text == "(";
        if (t[k].kind != Tok::Ident) return true;
        static const char* ops[] = { "AND","OR","XOR","NOT","SHL","SHR","MOD","EQ","NE","LT",
                                     "LE","GT","GE", nullptr };
        for (int n = 0; ops[n]; ++n) if (t[k].is(ops[n])) return false;
        return true;
    }

    Val ptrExpr() {
        if (i >= t.size()) throw Fail{"operand ends too early"};
        if (at("SHORT")) { ++i; Val v = ptrExpr(); v.isShort = true; return v; }
        if (at("OFFSET")) {
            ++i;
            Val v = ptrExpr();
            if (!v.reg.empty() || !v.regs.empty()) throw Fail{"OFFSET of a register operand"};
            v.mem = v.bracket = false;
            v.sreg.clear();
            v.size = 0;
            v.strucType.clear();
            v.offset = true;
            return v;
        }
        if (at("SEG")) {
            ++i;
            Val v = ptrExpr();
            if (!v.regs.empty() || v.text.empty()) throw Fail{"SEG of something without a segment"};
            const Symbol* s = ctx.syms->find(v.sym);
            bool base = s && (s->kind == SymKind::SegmentName || s->kind == SymKind::GroupName);
            Val r = number(base ? v.text : "SEG " + paren(v, P_ATOM), base ? P_ATOM : P_UNARY);
            r.offset = true;
            return r;
        }
        if (at("TYPE"))   { ++i; return sizeOf(0); }
        if (at("LENGTH")) { ++i; return sizeOf(1); }
        if (at("SIZE"))   { ++i; return sizeOf(2); }
        if (at("THIS") || at("WIDTH") || at("MASK") || at("SYMTYPE") || at("LARGE") || at("SMALL"))
            throw Fail{"operator " + upper(t[i].text)};

        // `word ptr x`; `word x` is IDEAL shorthand for the same
        if (i < t.size() && t[i].kind == Tok::Ident) {
            int size = typeSize(t[i].text);
            std::string u = upper(t[i].text);
            bool struc = !size && ctx.syms->strucs.count(u);
            if ((size || struc) && i + 1 < t.size() &&
                (t[i + 1].is("PTR") || (size && startsOperand(i + 1)))) {
                i += t[i + 1].is("PTR") ? 2 : 1;
                Val v = ptrExpr();
                if (!v.reg.empty()) throw Fail{"PTR on a register"};
                if (struc) { v.strucType = u; v.size = 0; }
                else       { v.strucType.clear(); v.size = size; }
                // a code label behind BYTE PTR is data; a number stays a number
                if (size != kNear && size != kFar && !v.sym.empty() && !v.offset) v.mem = true;
                return v;
            }
            if (at("PTR")) { ++i; return ptrExpr(); }
        }
        return colonExpr();
    }

    Val sizeOf(int what) {
        size_t from = i;
        Val v = ptrExpr();
        std::string type = !v.strucType.empty()
            ? nasmName(*ctx.syms, v.strucType) + "_size" : std::to_string(v.size);
        if (v.size == kNear) type = "0FFFFh";
        if (v.size == kFar)  type = "0FFFEh";
        const Symbol* s = (i == from + 1) ? ctx.syms->find(t[from].text) : nullptr;
        if (s && s->kind == SymKind::Struc) return number(type, P_ATOM);
        if (v.size == 0 && v.strucType.empty()) type = "0";
        if (what == 0) return number(type, P_ATOM);
        if (!s || s->kind != SymKind::Data) throw Fail{"LENGTH or SIZE of something other than a variable"};
        std::string count = "1";
        if (!s->count.empty()) {
            Val c = Eval(s->count, ctx, depth + 1).all();
            count = paren(c, P_UNARY);
        }
        if (what == 1) return number(count, P_ATOM);
        return number(count == "1" ? type : count + "*" + type, count == "1" ? P_ATOM : P_MUL);
    }

    Val colonExpr() {
        if (i + 1 < t.size() && t[i].kind == Tok::Ident && t[i + 1].isPunct(":")) {
            std::string name = t[i].text;
            if (isSegReg(name)) {
                i += 2;
                Val v = ptrExpr();
                if (!v.reg.empty() && !isSegReg(v.reg)) {       // IDEAL [es:bp+si]
                    v.regs.push_back(v.reg);
                    v.reg.clear();
                    v.size = 0;
                }
                if (!v.reg.empty()) throw Fail{"segment register used as an address"};
                v.sreg = lower(name);
                v.mem = true;
                return v;
            }
            const Symbol* s = ctx.syms->find(name);
            if (s && (s->kind == SymKind::SegmentName || s->kind == SymKind::GroupName)) {
                i += 2;
                Val v = ptrExpr();
                v.frame = upper(name);
                return v;
            }
            throw Fail{"cannot read '" + name + ":'"};
        }
        return postfix();
    }

    Val postfix() {
        Val v = primary();
        for (;;) {
            if (atP("[")) {                                     // v[bx]  [bx][si]  2[bx]
                v = add(v, primary(), false);
                v.mem = true;
            } else if (atP(".")) {
                ++i;
                v = add(v, field(v), false, true);
                v.mem = true;
            } else return v;
        }
    }

    Val fieldVal(const Field& f) const {
        Val v = number(nasmName(*ctx.syms, f.struc) + "." + f.name, P_ATOM);
        v.size = f.size;
        v.strucType = f.strucType;
        return v;
    }

    bool findField(const std::string& name, const std::string& struc, Val& out) const {
        const Field* hit = nullptr;
        for (const auto& s : ctx.syms->strucs) {
            if (!struc.empty() && s.first != struc) continue;
            for (const Field& f : s.second)
                if (upper(f.name) == upper(name)) {
                    if (hit) throw Fail{"field " + name + " exists in several STRUCs"};
                    hit = &f;
                }
        }
        if (hit) out = fieldVal(*hit);
        return hit != nullptr;
    }

    Val field(const Val& base) {
        if (i >= t.size()) throw Fail{"nothing after '.'"};
        Val v;
        if (t[i].kind == Tok::Ident &&
            (findField(t[i].text, base.strucType, v) ||
             (!base.strucType.empty() && findField(t[i].text, "", v)))) {
            ++i;
            return v;
        }
        return primary();
    }

    Val primary() {
        if (i >= t.size()) throw Fail{"operand ends too early"};
        Token k = t[i];
        if (k.isPunct("(")) {
            ++i;
            Val v = orExpr();
            if (!atP(")")) throw Fail{"missing )"};
            ++i;
            return v;
        }
        if (k.isPunct("[")) {
            ++i;
            Val v = orExpr();
            if (!atP("]")) throw Fail{"missing ]"};
            ++i;
            if (!v.reg.empty()) {
                if (isSegReg(v.reg)) throw Fail{"segment register used as an address"};
                v.regs.push_back(v.reg);
                v.reg.clear();
                v.size = 0;
            }
            v.bracket = true;
            if (!v.regs.empty() || !v.sym.empty() || v.opaque) v.mem = true;
            return v;
        }
        ++i;
        if (k.kind == Tok::Number) return number(k.text, P_ATOM);
        if (k.kind == Tok::String) {
            // 'AB' is 4142h in TASM and 4241h in NASM
            std::string b = decodeString(k.text);
            if (b.empty() || b.size() > 8) throw Fail{"string used as a number"};
            std::string r(b.rbegin(), b.rend());
            bool both = r.find('\'') != std::string::npos && r.find('"') != std::string::npos;
            if (both) {
                static const char* hex = "0123456789ABCDEF";
                std::string h = "0x";
                for (unsigned char c : b) { h += hex[c >> 4]; h += hex[c & 15]; }
                return number(h, P_ATOM);
            }
            return number(quoteBytes(r), P_ATOM);
        }
        if (k.kind != Tok::Ident) throw Fail{"cannot read '" + k.text + "'"};
        return name(k.text);
    }

    Val name(const std::string& n) {
        std::string u = upper(n);
        if (ctx.macroParams) {
            auto p = ctx.macroParams->find(u);
            if (p != ctx.macroParams->end()) {
                Val v = number("%" + std::to_string(p->second), P_ATOM);
                v.opaque = true;
                return v;
            }
        }
        if (ctx.procVars) {
            auto p = ctx.procVars->find(u);
            if (p != ctx.procVars->end()) return p->second;
        }
        if (isRegister(n)) {
            Val v;
            v.reg  = lower(n);
            v.size = registerSize(n);
            if (u == "ST") {
                v.reg = "st0";
                if (i + 2 < t.size() && atP("(") && t[i + 2].isPunct(")")) {
                    v.reg = "st" + t[i + 1].text;
                    i += 3;
                }
            }
            return v;
        }
        if (n == "$") {
            Val v = number("$", P_ATOM);
            v.sym = "$";
            v.size = kNear;
            return v;
        }
        if (n == "?") throw Fail{"? in an expression"};

        const SymbolTable& syms = *ctx.syms;
        const Symbol* s = syms.find(n);
        Val v = number(nasmName(syms, n), P_ATOM);
        if (!s) {
            Val f;
            if (findField(n, "", f)) return f;
            return v;                       // unknown: NASM will complain by name
        }
        switch (s->kind) {
        case SymKind::Data:
        case SymKind::Extern:
            v.sym = u;
            v.mem = true;
            v.size = s->size;
            v.strucType = s->strucType;
            break;
        case SymKind::Code:
            v.sym = u;
            v.size = s->size;
            v.strucType = s->strucType;
            break;
        case SymKind::SegmentName:
        case SymKind::GroupName:
            v.sym = u;
            v.offset = true;
            break;
        case SymKind::Struc:
            v.strucType = u;
            v.text = nasmName(syms, n) + "_size";
            break;
        case SymKind::Equate: {
            if (depth > 40) throw Fail{"equate " + n + " refers to itself"};
            if (splitList(s->value).size() > 1) { v.text_ = true; break; }
            EvalCtx plain;
            plain.syms = ctx.syms;
            Val e;
            try { e = Eval(s->value, plain, depth + 1).all(); }
            catch (Fail& f) { throw Fail{"equate " + n + ": " + f.why}; }
            bool isNumber = e.pure() && e.size == 0 && e.strucType.empty() && !e.offset;
            bool distance = e.pure() == false && e.reg.empty() && e.regs.empty() && !e.mem;
            if (isNumber || (distance && e.sym == "$")) break;      // keep the name
            if (s->conflicting) throw Fail{"equate " + n + " has several meanings"};
            return e;
        }
        default:
            break;
        }
        return v;
    }

    // a + b, a - b, a[b], a.b: addresses, registers and numbers add up.
    Val add(Val a, Val b, bool minus, bool field = false) {
        for (Val* x : { &a, &b })
            if (!x->reg.empty()) {
                if (isSegReg(x->reg)) throw Fail{"segment register in an expression"};
                x->regs.push_back(x->reg);
                x->reg.clear();
                x->size = 0;
            }
        if (a.text_ || b.text_) throw Fail{"list used as a number"};
        Val v = a;
        if (minus) {
            if (!b.regs.empty()) throw Fail{"subtracting a register"};
            if (!b.sym.empty()) {
                if (a.sym.empty()) throw Fail{"subtracting an address from a number"};
                // the distance between two places is a number
                v.sym.clear();
                v.offset = false;
                v.size = 0;
                v.strucType.clear();
                v.mem = a.bracket || !a.regs.empty();
            }
        } else {
            v.regs.insert(v.regs.end(), b.regs.begin(), b.regs.end());
            if (!a.sym.empty() && !b.sym.empty()) throw Fail{"adding two addresses"};
            if (v.sym.empty()) v.sym = b.sym;
            v.mem = a.mem || b.mem;
            v.bracket = a.bracket || b.bracket;
            v.offset = a.offset || b.offset;
            bool right = field ? (b.size || !b.strucType.empty()) : (!a.size && a.strucType.empty());
            if (right) { v.size = b.size; v.strucType = b.strucType; }
            if (v.sreg.empty()) v.sreg = b.sreg;
            else if (!b.sreg.empty() && b.sreg != v.sreg) throw Fail{"two segment overrides"};
            if (v.frame.empty()) v.frame = b.frame;
        }
        v.opaque = a.opaque || b.opaque;
        if (b.text.empty()) return v;
        if (a.text.empty()) {
            v.text = minus ? "-" + paren(b, P_UNARY + 1) : b.text;
            v.prec = minus ? (int)P_UNARY : b.prec;
            return v;
        }
        std::string r = paren(b, minus ? P_ADD + 1 : P_ADD);
        v.text = paren(a, P_ADD) + (minus ? "-" : (r[0] == '-' ? "" : "+")) + r;
        v.prec = P_ADD;
        return v;
    }
};

} // namespace

bool evaluate(const std::string& text, const EvalCtx& ctx, Val& out, std::string& err) {
    try {
        out = Eval(text, ctx, 0).all();
        return true;
    } catch (Fail& f) {
        err = f.why;
        return false;
    }
}

} // namespace t2nt
