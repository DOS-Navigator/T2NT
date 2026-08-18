# T2NT

A transpiler that converts 16-bit Turbo Assembler (TASM/MASM) source to
Netwide Assembler (NASM) syntax.

Its purpose is to remove the need for TASM itself. TASM is a 16-bit DOS
program and proprietary; 64-bit Windows cannot execute 16-bit binaries at
all. Translating to NASM lets the same sources be assembled by a FLOSS
assembler that runs natively.

## Building

No Flex, no Bison, no CMake required, and no MSYS/Cygwin. `t2nt` is
self-contained C++17.

**Windows:**

    build.bat

Picks up MSVC automatically (via `vswhere`), falling back to `g++` or
`clang++`. Produces `bin\t2nt.exe`.

**Anywhere with a C++17 compiler:**

    c++ -std=c++17 -O2 -Isrc src/main.cpp src/lexer/lexer.cpp \
        src/parser/parser.cpp src/ir/ir.cpp src/codegen/nasmgen.cpp -o t2nt

A `CMakeLists.txt` is also provided if you prefer CMake.

## Usage

    t2nt <input.tasm> [output.nasm] [options]

      -v, --verbose   report diagnostics and symbol classification
      -q, --quiet     suppress diagnostics
          --stdout    write to stdout instead of a file
      -h, --help      show help

If the output name is omitted, the input name is reused with a `.nasm`
extension. Exit codes: `0` clean, `1` usage/IO error, `3` translated but
with diagnostics worth reading.

Then assemble:

    nasm -f obj  file.nasm            # linkable 16-bit OMF object
    nasm -f bin -o file.com file.nasm # .COM image (.MODEL TINY / ORG 100h)

## What it translates

The interesting one is memory semantics: in TASM `mov ax,var` loads the
*contents* of `var`, while in NASM the identical text loads its *address*.
Getting that right needs a symbol table, which is the main reason this is a
transpiler rather than a pile of regular expressions.

Also handled: `byte ptr X` → `byte [X]`, segment overrides
(`es:[di]` → `[es:di]`), `offset`, `var[bx]` → `[var+bx]`, `SEGMENT`/`ENDS`,
`PROC`/`ENDP`, `PUBLIC`/`EXTRN` → `GLOBAL`/`EXTERN`, `MACRO`/`ENDM` with
`IFNB` → `%macro` with `%if %0 >= n`, `REPT`, `dup()`, `STRUC`, TASM
**IDEAL mode**, `LOCALS @@` labels, and labels that collide with NASM
keywords.

Constructs with no NASM equivalent (`ASSUME`, `.MODEL`, `END`) are emitted
as `; [t2nt]` comments rather than dropped silently, so the output can be
audited against the original.

## Status

Verified against the ten TASM modules of
[DOS-Navigator/DNR](https://github.com/DOS-Navigator/DNR): all ten
transpile, two currently assemble clean under NASM 3.02, and the `VGA33`
output is byte-identical to a hand-converted reference.

See [STATUS.md](STATUS.md) for the per-module table and the known gaps.

## License

GPL. See [LICENSE](LICENSE).
