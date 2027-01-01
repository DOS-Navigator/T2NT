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

    c++ -std=c++17 -O2 -Isrc src/main.cpp src/*/*.cpp -o t2nt

A `CMakeLists.txt` is also provided if you prefer CMake. Its tests need
Python 3 and NASM.

## Usage

    t2nt <input.tasm> [output.nasm] [options]

      -v, --verbose   report diagnostics and symbol classification
      -q, --quiet     suppress diagnostics
          --stdout    write to stdout instead of a file
      -h, --help      show help

If the output name is omitted, the input name is reused with a `.nasm`
extension; the input file itself is never overwritten. Exit codes: `0` clean, `1` usage/IO error, `3` translated but
with diagnostics worth reading.

Then assemble:

    nasm -f obj  file.nasm            # linkable 16-bit OMF object
    nasm -f bin -o file.com file.nasm # .COM image (.MODEL TINY / ORG 100h)

## What it translates

In TASM `mov ax,var` loads the *contents* of `var`, while in NASM the
identical text loads its *address*. TASM also takes the size of `inc var` from
the variable, its segment register from `ASSUME`, and makes `call dwordvar` a
far call. So t2nt keeps a symbol table and evaluates operands as typed
expressions instead of replacing text.

Also handled: `byte ptr X` → `byte [X]`, segment overrides
(`es:[di]` → `[es:di]`), `offset`, `var[bx]` → `[var+bx]`, `SEGMENT`/`ENDS`,
`PROC`/`ENDP` with `ARG`, `LOCAL` and `USES`, `PUBLIC`/`EXTRN` →
`GLOBAL`/`EXTERN`, macros, `REPT`, nested `dup()`, `STRUC`, `INCLUDE`, TASM
**IDEAL mode**, `LOCALS @@` labels, and labels that collide with NASM
keywords.

Constructs with no NASM equivalent (`ASSUME`, `.MODEL`, `END`) are emitted
as `; [t2nt]` comments rather than dropped silently, so the output can be
audited against the original. Anything t2nt cannot translate becomes a
`%error` line, so NASM stops there instead of assembling something else.

## Status

All ten TASM modules of
[DOS-Navigator/DNR](https://github.com/DOS-Navigator/DNR) translate and
assemble. Their code was compared, instruction by instruction, with what
Microsoft's `ml.exe` makes of the original sources. It is the same, except
for the entry and exit code of procedures in one module. Nothing has been
linked into a program and run yet.

See [STATUS.md](STATUS.md) for the table, what the comparison does not show,
and what is refused.

## License

GPL. See [LICENSE](LICENSE).
