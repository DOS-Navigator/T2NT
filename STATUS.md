# T2NT status

Measured on Windows 11 with NASM 3.02, 2027-01-01.

## What this is

`t2nt` translates 16-bit TASM and MASM assembly to NASM. It is a
self-contained C++17 program with no external dependencies.

    build.bat                       # -> bin\t2nt.exe
    t2nt <input.asm> [output.nasm] [-v|-q|--stdout]

Exit codes: `0` clean, `1` usage or file error, `3` translated with
diagnostics.

What cannot be translated faithfully does not assemble: it becomes a `%error`
line in the output and a diagnostic. NASM then stops there instead of
assembling something else.

## The ten modules of DOS Navigator

All ten `.ASM` files in `DOS-Navigator/DNR` translate without diagnostics and
assemble with `nasm -f obj`. `DN` and `VGA33`, which are `.COM` programs, also
assemble with `nasm -f bin`.

TASM does not run on 64-bit Windows, so the result was compared with another
assembler that reads the original sources: Microsoft's `ml.exe`, which still
writes 16-bit object files. `tests/against_ml.py` takes both objects apart and
compares every instruction, and every address the linker fills in with its
target and frame.

| Module | Instructions | Linker addresses | Against `ml.exe` |
|---|---|---|---|
| CPUTYPE | 201 | 2 | the same |
| DN | 1073 | 64 | the same |
| FORMAT | 155 | 0 | the same |
| GETCPU | 291 | 19 | the same |
| LZWC2 | 322 | 213 | the same |
| LZWD2 | 139 | 72 | the same |
| SYSINT | 364 | 38 | the same |
| SYSINT with `_DPMI_` | 414 | 47 | the same, see `OFFSET` below |
| UUE2INC | 325 | | the same but for procedure frames |
| VGA33 | 229 | 0 | the same |
| _MHZ | 254 | 1 | the same |

Instruction counts include data, which is disassembled along with the code.

What this does not show:

- The reference is `ml.exe`, not TASM. TASM's own choice between two encodings
  of one instruction, or between a short and a long jump, may differ.
- For UUE2INC both assemblers write the entry and exit of each procedure
  themselves. The argument offsets agree; the instructions differ (`leave`
  against `mov sp,bp` and `pop bp`) and so does the place of its one local
  byte. TASM's own choice there is not known.
- `ml.exe` needs the TASM-only spellings (IDEAL mode, `LOCALS`) rewritten
  first. The test does that with its own regular expressions, without t2nt.
- Nothing was linked into a program and run.

## What is translated

- **Operands** are evaluated as typed expressions, not rewritten as text:
  contents or address, size from the variable, `PTR` anywhere TASM allows it,
  `v[bx][si]+2`, `.field`, equates that stand for operands.
- **Segment registers** follow `ASSUME`: a variable only `CS` reaches gets `cs:`.
- **Calls and jumps** through a dword variable are far; a call to a far
  procedure, and `ret` in one, are far too.
- **Procedures** with a language (`.MODEL TPASCAL`, `PROC PASCAL`): `ARG`,
  `LOCAL` and `USES` write the entry and exit code.
- **Macros** stay NASM macros where that is safe and are expanded where their
  arguments, `ASSUME` or `RET` would change the meaning.
- **Local labels** (`LOCALS`, IDEAL mode) keep TASM's scope.
- **Numbers**: TASM's operator precedence, `'AB'` = 4142h, true = -1, `RADIX`.
- **Data**: nested and mixed `DUP`, `?`, `STRUC` with initial values, far
  pointers in `dd`.
- `SEGMENT`, `GROUP`, `.MODEL`, `EXTRN`, `INCLUDE`, `IF`..., `REPT`, `IRP`.
- Names NASM reserves get its `$` prefix; names keep the case of their
  definition, as TASM ignores case and NASM does not.

## Refused, with a message

`RECORD`, `UNION`, `ENUM`, TASM's object extensions, `WHILE`, `EXITM`,
`GOTO`, `COMM`, `STARTUPCODE`, `.EXIT`, the `ERR` family, nested structures,
`%` in macro arguments, `.MODEL FLAT`.

Refused because assemblers disagree or TASM's reading is unclear: `mov ax,[5]`
in MASM mode, a code label as an operand without `OFFSET`.

## Known differences

- `OFFSET x` in a grouped segment counts from the group, as IDEAL mode and
  programs with `DS` on the group need. MASM 5.1 counts from the segment.
  They differ only if other segments come first in the group.
- NASM 3.01 rejects `GLOBAL` for a name that is also an instruction, even with
  the `$` prefix. `GETCPU` exports `CPUID` and needs another version; 3.02
  accepts it.
- With `.MODEL` and a C language TASM puts an underscore in front of public
  names. t2nt does not, and says so.
- In models with several code segments the segment is called `_TEXT`, and
  t2nt says so.

## Tests

    python tests/run_tests.py bin/t2nt.exe --modules ../DNR/src/asm
    python tests/against_ml.py bin/t2nt.exe <ml.exe> ../DNR/src/asm [--cases]

`run_tests.py` holds 129 small sources with known machine code, ten of which
must be refused. 103 of them were confirmed with `ml.exe` (`--cases`); most of
the others use TASM syntax it does not read. With `--modules` it also checks
that the modules still give the code that was compared with `ml.exe`, by the
fingerprints in `tests/modules.json`. GitHub runs it on Linux and Windows.
