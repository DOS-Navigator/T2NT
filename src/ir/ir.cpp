// t2nt symbol table.
//
// The symbol table is what makes the translation possible. In TASM
// `mov ax, var` loads the CONTENTS of var with the size var was declared
// with, through whichever segment register ASSUME says reaches it; in NASM
// the same text loads its ADDRESS. All of that is known only from symbols.

#include "../t2nt.h"

namespace t2nt {

Symbol& SymbolTable::add(const std::string& name, SymKind k, int size,
                         const std::string& segment) {
    std::string key = upper(name);
    auto it = syms_.find(key);
    if (it == syms_.end()) {
        Symbol s;
        s.name    = name;
        s.kind    = k;
        s.size    = size;
        s.segment = upper(segment);
        it = syms_.emplace(key, s).first;
    } else if (it->second.kind == SymKind::Unknown) {
        it->second.kind = k;
        it->second.size = size;
        it->second.segment = upper(segment);
    }
    ++it->second.defs;
    return it->second;
}

const Symbol* SymbolTable::find(const std::string& name) const {
    auto it = syms_.find(upper(name));
    return (it == syms_.end()) ? nullptr : &it->second;
}

Symbol* SymbolTable::find(const std::string& name) {
    auto it = syms_.find(upper(name));
    return (it == syms_.end()) ? nullptr : &it->second;
}

// TASM ignores case, NASM does not: every use takes the spelling of the
// definition. Names NASM reserves get its `$` prefix.
std::string nasmName(const SymbolTable& syms, const std::string& name) {
    auto l = syms.localNames.find(upper(name));
    if (l != syms.localNames.end()) return l->second;
    const Symbol* s = syms.find(name);
    std::string n = s ? s->name : name;
    return isNasmReserved(n) ? "$" + n : n;
}

} // namespace t2nt
