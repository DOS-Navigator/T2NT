// t2nt IR support - symbol table.
//
// The symbol table is what makes the memory-operand rewrite possible.
// In TASM/MASM `mov ax, var` loads the CONTENTS of var; in NASM the same
// text loads its ADDRESS. Getting that right requires knowing which bare
// identifiers name data. Everything else about the translation is syntactic.

#include "../t2nt.h"

namespace t2nt {

void SymbolTable::add(const std::string& name, SymKind k, const std::string& sizeHint) {
    if (name.empty()) return;
    std::string key = upper(name);
    auto it = syms_.find(key);
    if (it == syms_.end()) {
        Symbol s;
        s.name = name;
        s.kind = k;
        s.sizeHint = sizeHint;
        syms_[key] = s;
    } else {
        // Promote Unknown to a real kind; keep the first concrete answer.
        if (it->second.kind == SymKind::Unknown) it->second.kind = k;
        if (it->second.sizeHint.empty()) it->second.sizeHint = sizeHint;
    }
}

const Symbol* SymbolTable::find(const std::string& name) const {
    auto it = syms_.find(upper(name));
    return (it == syms_.end()) ? nullptr : &it->second;
}

bool SymbolTable::isKnown(const std::string& name) const {
    return find(name) != nullptr;
}

// Only Data and Extern-data symbols get bracketed. Code labels, equates,
// segment names, struc names and macro names must stay bare.
bool SymbolTable::isMemory(const std::string& name) const {
    const Symbol* s = find(name);
    if (!s) return false;
    return s->kind == SymKind::Data || s->kind == SymKind::Extern;
}

} // namespace t2nt
