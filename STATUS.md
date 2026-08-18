# T2NT status

Measured on native Windows 11, 2026-08-18.

## What this is

`t2nt` transpiles 16-bit TASM/MASM assembly to NASM syntax. It is a
self-contained C++17 program with **no external dependencies** - no Flex,
no Bison, no MSYS/Cygwin. It builds with MSVC, MinGW g++ or clang++.

    build.bat                       # -> bin\t2nt.exe
    t2nt <input.tasm> [output.nasm] [-v|-q|--stdout]

Exit codes: `0` clean, `1` usage/IO error, `3` translated with diagnostics.

## Why the architecture changed

`main` carried a Flex/Bison skeleton whose `CMakeLists.txt` hardcoded
`C:/tools/msys64/usr/lib/libfl.a`, and whose `main.cpp`, `ast.cpp`, `ir.cpp`
and `nasmgen.cpp` were **0 bytes**.

The `tasm-to-nasm-transpiler` branch had a real parser, but its code
generator did not translate: its own committed fixture, `test.nasm`, is
byte-identical to `test.tasm` apart from an appended `end main`, still
emitting `main proc`, `.model` and `endp` - none of which is valid NASM.

Assembly is line-oriented, so a hand-written scanner is both simpler and
more faithful (it preserves comments and columns, which a transpiler must).
Dropping Flex/Bison also removes the last reason to install MSYS.

## Verified results

Against the ten TASM modules in `DOS-Navigator/DNR`:

| Module   | Transpiles | NASM assembles | Note |
|----------|-----------|----------------|------|
| VGA33    | yes | **yes** (`-f bin`) | output **byte-identical** to the hand-converted reference on the DNR `initial-analysis-and-toolchain-investigation` branch (SHA-256 match, 150 bytes) |
| _MHZ     | yes | **yes** (`-f obj`) | assembles clean; flat binary is 501 B vs the hand-converted 498 B, so **not** byte-identical - difference not yet explained |
| GETCPU   | yes | no (1 error)   | |
| LZWD2    | yes | no (4 errors)  | |
| FORMAT   | yes | no (5 errors)  | |
| SYSINT   | yes | no (6 errors)  | |
| LZWC2    | yes | no (6 errors)  | |
| CPUTYPE  | yes | no (11 errors) | |
| DN       | yes | no (13 errors) | |
| UUE2INC  | yes | no (26 errors) | `LOCAL`/`ARG` macro directives unimplemented |

**2 of 10 assemble clean.** All ten transpile without crashing.

## Translations implemented

- Memory semantics: bare data symbols gain brackets (`mov ax,var` ->
  `mov ax,[var]`). This is the transform that requires a symbol table and
  is the main reason a transpiler beats sed.
- `byte ptr X` -> `byte [X]`; `ptr` dropped, size hoisted out of brackets
  (`[word ptr T+2]` -> `word [T+2]`), and accepted after a segment
  override (`ds:word ptr [x]`).
- `es:[di]` -> `[es:di]`; `var[bx]` -> `[var+bx]`; `offset X` -> `X`.
- `SEGMENT byte use16 public 'CODE'` -> `SEGMENT n ALIGN=1 PUBLIC CLASS=CODE USE16`.
- `PROC`/`ENDP` -> labels; `PUBLIC`/`EXTRN` -> `GLOBAL`/`EXTERN`.
- `MACRO`/`ENDM` -> `%macro`/`%endmacro` with `p` -> `%1`; `IFNB <p>` ->
  `%if %0 >= n`.
- `REPT`/`ENDM` -> `%rep`/`%endrep`.
- `N dup(v)` -> `times N db v`; `dup(?)`/`?` -> `resb N`.
- Multi-value `EQU` and memory-alias `EQU` -> `%define`.
- TASM **IDEAL mode**: `IDEAL`, `MODEL`, `CODESEG`, `P8086`/`P386`,
  `JUMPS`, `LOCALS`, `TITLE`, and directive-first forms (`PROC name FAR`).
- `LOCALS @@` local labels: `@@Low` -> `.Low`.
- `PUSH Di Si` -> two `push` instructions.
- Labels colliding with NASM keywords get a `$` prefix - DNR's `GETCPU.ASM`
  really does declare `CPU PROC NEAR`.
- Expression operators: `not`/`shl`/`shr`/`and`/`or`/`xor`/`mod` -> `~ << >> & | ^ %`.
- `ASSUME`, `.MODEL`, `END` and `ENDS` are emitted as `; [t2nt]` comments
  so nothing is silently lost.

## Known gaps

1. `LOCAL` and `ARG` inside macros (all 26 UUE2INC errors).
2. `STRUC` field references (`[bx].field`).
3. `rep lods byte [es:si]` - NASM rejects the sized form here.
4. Forward-referenced data symbols: the symbol table is built in one pass,
   so a symbol first *used* before it is *defined* is not bracketed. This is
   the likely cause of several "inconsistently redefined" errors.
5. `.386`-gated instruction selection: `CPU` is emitted from the highest
   directive seen, which is not always what the source intends per-section.
