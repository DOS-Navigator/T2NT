#!/usr/bin/env python3
"""Tests for t2nt: small TASM sources with known machine code.

    python tests/run_tests.py <t2nt> [--nasm nasm] [--modules DNR/src/asm]

A case is a body placed in one 16-bit segment reached by CS and DS. The bytes
are what TASM defines them to be; those Microsoft's ml.exe can assemble were
checked with it (see against_ml.py). REFUSED cases are ones t2nt does not
translate: it has to say so and NASM has to stop, never assemble quietly.
"""
import argparse
import concurrent.futures
import json
import pathlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from against_ml import Omf, fingerprint                          # noqa: E402

HEAD = "code segment byte public 'CODE'\nassume cs:code,ds:code\n"
TAIL = "\ncode ends\nend\n"
REFUSED = None
V = "v dw 1234h\n"

CASES = [
    # --- memory or address
    ("variable", V + "mov ax,v", "3412 a10000"),
    ("variable defined later", "mov ax,v\n" + V, "a10300 3412"),
    ("store to variable defined later", "mov v,ax\n" + V, "a30300 3412"),
    ("other case", V + "mov AX,V", "3412 a10000"),
    ("OFFSET", V + "mov ax,offset v", "3412 b80000"),
    ("OFFSET minus OFFSET", "a: nop\nb: mov cx,offset b - a", "90 b90100"),
    ("variable plus number", "v dw 1,2\nmov ax,v+2", "0100 0200 a10200"),
    ("PTR variable plus number", "v dw 1,2\nmov ax,word ptr v+2", "0100 0200 a10200"),
    ("bracketed variable", V + "mov ax,[v]", "3412 a10000"),
    ("equate for a variable", V + "w equ v\nmov ax,w", "3412 a10000"),
    ("equate for an operand", "p equ (word ptr [bp+4])\nmov ax,p\ninc p", "8b4604 ff4604"),
    ("index on an operand equate", "b equ (byte ptr [bp-14])\nlea si,b[12]", "8d76fe"),
    ("v[bx]", V + "mov ax,v[bx]", "3412 8b870000"),
    ("v[bx+2]", V + "mov ax,v[bx+2]", "3412 8b870200"),
    ("v[bx][si]", V + "mov ax,v[bx][si]", "3412 8b800000"),
    ("v+2[bx]", V + "mov ax,v+2[bx]", "3412 8b870200"),
    ("[bx][si]", "mov ax,[bx][si]", "8b00"),
    ("[bx]+2", "mov ax,[bx]+2", "8b4702"),
    ("2[bx]", "mov ax,2[bx]", "8b4702"),
    ("[bx].2", "mov ax,[bx].2", "8b4702"),
    ("lea of a label", "l: lea di,l", "8d3e0000"),
    ("segment and number", "mov ax,es:[41Ah]", "26a11a04"),

    # --- operand size
    ("inc byte variable", "v db 5\ninc v", "05 fe060000"),
    ("inc word variable", "v dw 5\ninc v", "0500 ff060000"),
    ("number into word variable", "v dw 5\nmov v,1", "0500 c70600000100"),
    ("number into LABEL type", "v label byte\ndw 5\nmov v,1", "0500 c606000001"),
    ("shift by CL", "v dw 5\nshl v,cl", "0500 d3260000"),
    ("push variable", V + "push v", "3412 ff360000"),
    ("movzx byte variable", ".386\nv db 5\nmovzx ax,v", "05 0fb6060000"),
    ("les of a dword variable", "v dd 0\nles di,v", "00000000 c43e0000"),
    ("les dword ptr", V + "les di,dword ptr v", "3412 c43e0000"),
    ("type after the segment", "pop ds:word ptr [40h]", "8f064000"),
    ("typed number", "k equ (word ptr 1Ch)\nmov di,ds:k", "8b3e1c00"),

    # --- segment overrides
    ("es:[di]", "mov ax,es:[di]", "268b05"),
    ("redundant ds:", "mov ax,ds:[bx]", "8b07"),
    ("ds:[bp]", "mov ax,ds:[bp]", "3e8b4600"),
    ("ASSUME gives cs:", "assume ds:nothing\n" + V + "mov ax,v", "3412 2ea10000"),
    ("ASSUME gives cs: for a call", "assume ds:nothing\nv dd 0\ncall v", "00000000 2eff1e0000"),
    ("variable indexed by bp", "assume ss:nothing\n" + V + "mov ax,v[bp]", "3412 3e8b860000"),

    # --- branches
    ("call word variable", V + "call v", "3412 ff160000"),
    ("call dword variable", "v dd 0\ncall v", "00000000 ff1e0000"),
    ("jmp dword variable", "v dd 0\njmp v", "00000000 ff2e0000"),
    ("jmp dword ptr", "jmp dword ptr [bx]", "ff2f"),
    ("jmp word ptr", "jmp word ptr [bx]", "ff27"),
    ("jmp register", "jmp bx", "ffe3"),
    ("jump to a label before data", "a: db 1\njmp a", "01 ebfd"),
    ("jmp $+2", "jmp $+2", "eb00"),
    ("loop $", "loop $", "e2fe"),
    ("jcxz short", "l: jcxz short l", "e3fe"),
    ("long conditional jump", "jz l\ndb 200 dup (0)\nl:", "7503e9c800" + "00" * 200),

    # --- procedures
    ("ret in a far procedure", "p proc far\nret\np endp", "cb"),
    ("ret in a near procedure", "p proc near\nret\np endp", "c3"),
    ("ret 4 in a far procedure", "p proc far\nret 4\np endp", "ca0400"),
    ("near procedure in a far one", "p proc far\nret\nq proc near\nret\nq endp\nret\np endp", "cb c3 cb"),
    ("call a far procedure", "p proc far\nret\np endp\ncall p", "cb 0e e8fbff"),
    ("arguments, locals and uses",
     "p proc pascal near\nuses ds\nlocal l:byte\narg a:dword,b:word\nles di,a\nmov cx,b\nmov l,1\nret\np endp",
     "55 89e5 83ec02 1e c47e06 8b4e04 c646fe01 1f 89ec 5d c20600"),
    ("argument without a frame writer", "p proc near\narg a:word,b:word\nmov ax,b\nret\np endp", "8b4606 c3"),

    # --- numbers and expressions
    ("two characters in a word", "mov ax,'DN'", "b84e44"),
    ("one character", "cmp al,'D'", "3c44"),
    ("character arithmetic", "cmp dl,'0'+10", "80fa3a"),
    ("shl before +", "mov ax,1 shl 2 + 1", "b80500"),
    ("not before and", "mov ax,not 1 and 7", "b80600"),
    ("negative division", "mov ax,-7 / 2", "b8fdff"),
    ("true is -1", "mov ax,5 eq 5", "b8ffff"),
    ("high and low", "mov ah,high 1234h\nmov al,low 1234h", "b412 b034"),
    ("type, length, size", "v dw 3 dup (0)\nmov ax,type v\nmov ax,length v\nmov ax,size v",
     "000000000000 b80200 b80300 b80600"),
    ("radix suffixes", "db 0ffh,101b,17o,10d", "ff050f0a"),
    ("RADIX 16", "radix 16\ndb 10,0ff\nradix 10\ndb 10", "10ff0a"),
    ("equate with an operator", "k equ 1 shl 4\nmov ax,k", "b81000"),
    ("distance", "v db 'abc'\nn equ $-v\nmov cx,n", "616263 b90300"),
    ("redefined number", "n = 1\ndb n\nn = n+1\ndb n", "01 02"),

    # --- data
    ("dup", "db 3 dup (7)", "070707"),
    ("dup in a list", "db 1,2 dup (7),9", "01 0707 09"),
    ("dup of a list", "db 2 dup (1,2)", "01020102"),
    ("nested dup", "db 2 dup (2 dup (3),4)", "030304030304"),
    ("dup with an expression", "db 1+2 dup (7)", "070707"),
    ("list equate in a dup", "s equ 8Bh,0C6h\ndb 2 dup (s)", "8bc68bc6"),
    ("? in a list", "db 1,?,2", "010002"),
    ("doubled quote", "db 'it''s'", "69742773"),
    ("both quotes", "db 'a''\"b'", "61272262"),
    ("semicolon in a string", "db 'a;b'", "613b62"),
    ("percent in a string", "db '%1$'", "253124"),
    ("characters in a word", "dw 'AB'", "4241"),
    ("characters in a dword", "dd 'ABCD'", "44434241"),
    ("struc", "s struc\na dw 1\nb db 2\nc dw 3\ns ends\nv s <>\nw s <7,,9>\nmov ax,w.c\nmov w.b,4\nmov al,[bx].b",
     "0100020300 0700020900 a10800 c606070004 8a4702"),

    # --- instructions
    ("push two registers", "push ax bx", "5053"),
    ("rep movsb", "rep movsb", "f3a4"),
    ("rep lods with an override", "rep lods byte ptr es:[si]", "f326ac"),
    ("segcs before rep", "segcs rep movsw", "2ef3a5"),
    ("segcs xlat", "segcs xlat", "2ed7"),
    ("movs with an override", "movs byte ptr es:[di],byte ptr cs:[si]", "2ea4"),
    ("int 3", "int 3", "cc"),
    ("fdiv without operands", ".386\n.387\nfdiv", "def9"),
    ("WAIT for the 8087", "v dq 0\nfld v", "0000000000000000 9bdd060000"),

    # --- macros, labels, conditions
    ("macro with a number", "m macro x\nmov ax,x\nendm\nm 5", "b80500"),
    ("macro with a variable", "v dw 7\nm macro x\nmov ax,x\nendm\nm v\nm 5", "0700 a10000 b80500"),
    ("macro with an offset", "v dw 7\nm macro x\nmov ax,x\nendm\nm <offset v>", "0700 b80000"),
    ("macro argument is text", "m macro x\ndb x*2\nendm\nm 1+2", "05"),
    ("macro, missing argument", "m macro x,y\ndb x\nifnb <y>\ndb y\nendif\nendm\nm 1\nm 1,2", "01 0102"),
    ("macro with local labels", "m macro\nlocal l\nl: jmp l\nendm\nm\nm", "ebfe ebfe"),
    ("macro with a glued name", "m macro r\npush r&x\nendm\nm a", "50"),
    ("macro with the name of an instruction", "cpuid macro\ndb 1\nendm\nCPUID", "01"),
    ("macro under two ASSUMEs", "v dw 7\nm macro\nmov ax,v\nendm\nm\nassume ds:nothing\nm", "0700 a10000 2ea10000"),
    ("ret in a macro", "m macro\nret\nendm\np proc far\nm\np endp", "cb"),
    ("irp", "irp r,<ax,bx>\npush r\nendm", "5053"),
    ("rept", "rept 3\nnop\nendm", "909090"),
    ("rept with a symbol", "n = 2\nrept n\nnop\nendm", "9090"),
    ("text equate", "r equ <ax>\npush r", "50"),
    ("local label in two procedures",
     "locals @@\na proc near\n@@l: jmp short @@l\na endp\nb proc near\n@@l: jmp short @@l\nb endp", "ebfe ebfe"),
    ("local label behind a variable",
     "locals @@\na proc near\n@@l: nop\nv db 1\njmp @@l\na endp\nb: nop\n@@l: jmp @@l", "90 01 ebfc 90 ebfe"),
    ("@@ without LOCALS", "@@a: nop\nb: jmp @@a", "90 ebfd"),
    ("if, else", "k equ 0\nif k\ndb 1\nelse\ndb 2\nendif", "02"),
    ("ifdef", "k equ 0\nifdef k\ndb 1\nendif\nifdef q\ndb 2\nendif", "01"),
    ("name NASM reserves", "cpu: jmp CPU", "ebfe"),
    ("comment ending in a backslash", "nop ; a\\\nnop ; b", "9090"),
    ("COMMENT block", "comment * a\nmov ax,bx\n*\nnop", "90"),
    ("text after END", "nop\ncode ends\nend\n ---- text ----\ncode segment", "90"),

    # --- IDEAL mode
    ("IDEAL operands", "ideal\nv dw 5\nmov [v],1\nmov ax,[word ptr v+2]\nlea ax,[2+bx]",
     "0500 c70600000100 a10200 8d4702"),
    ("IDEAL number in brackets", "ideal\nmov ax,[5]", "a10500"),
    ("IDEAL procedure", "ideal\nproc p far\n@@l: jmp @@l\nret\nendp p", "ebfe cb"),

    # --- must not assemble
    ("number in brackets, MASM mode", "mov ax,[5]", REFUSED),
    ("no ASSUME for the segment", "assume cs:nothing,ds:nothing\n" + V + "mov ax,v", REFUSED),
    ("code label without OFFSET", "l: mov ax,l", REFUSED),
    ("unknown directive", "r record a:3,b:5", REFUSED),
    ("unknown word", "startupcode", REFUSED),
    ("unknown macro", "frobnicate ax", REFUSED),
    ("missing include file", "include nowhere.inc", REFUSED),
    ("undefined local label", "locals @@\njmp @@x", REFUSED),
    ("size that does not fit", "v db 1\nmov ax,v", REFUSED),
    ("unknown operator", "mov ax,mask v", REFUSED),
]


def run(*args):
    r = subprocess.run([str(a) for a in args], capture_output=True, timeout=60)
    return r.returncode, (r.stdout + r.stderr).decode("latin-1")


def assemble(nasm, src, fmt="bin", symbol=""):
    dst = src.with_suffix("." + fmt)
    rc, msg = run(nasm, *(["-d" + symbol] if symbol else []), "-f", fmt, "-o", dst, src)
    text, errors = src.read_bytes().decode("latin-1").split("\n"), []
    for x in msg.splitlines():
        m = re.search(r":(\d+): (?:error|fatal): (.*)", x)
        if m:
            errors.append(f"{m[2]}: {text[int(m[1]) - 1].strip()}")
    return (dst.read_bytes() if rc == 0 else None), errors


def check_case(t2nt, nasm, tmp, n, case):
    name, body, want = case
    src = tmp / f"case{n:03}.asm"
    src.write_bytes((HEAD + body + TAIL).encode("latin-1"))
    dst = src.with_suffix(".nasm")
    rc, msg = run(t2nt, src, dst)
    if rc not in (0, 3):
        return f"{name}: t2nt exit {rc}: {msg.strip()}"
    got, errors = assemble(nasm, dst)
    if want is REFUSED:
        return None if got is None else f"{name}: should be refused, assembled to {got.hex()}"
    want = bytes.fromhex(want)
    if got is None:
        return f"{name}: NASM: {errors[:2]}"
    if got != want:
        return f"{name}: want {want.hex()} got {got.hex()}"
    if rc != 0:
        return f"{name}: right, but with diagnostics: {msg.strip()}"
    return None


def check_cli(t2nt, tmp):
    bad = []
    src = tmp / "keep.nasm"
    src.write_text("nop\n")
    rc, _ = run(t2nt, src)
    if rc != 1 or src.read_text() != "nop\n":
        bad.append("input file overwritten by the default output name")
    rc, _ = run(t2nt, src, src)
    if rc != 1 or src.read_text() != "nop\n":
        bad.append("input file overwritten when named as the output")
    if run(t2nt, tmp / "missing.asm")[0] != 1:
        bad.append("missing input file: exit code")
    if run(t2nt, "--nonsense")[0] != 1:
        bad.append("unknown option: exit code")
    (tmp / "part.inc").write_text("v dw 7\n")
    (tmp / "main.asm").write_text(HEAD + "include part.inc\nmov ax,v" + TAIL)
    rc, out = run(t2nt, tmp / "main.asm", "--stdout")
    if rc != 0 or "mov ax,[v]" not in out:
        bad.append("include file not read")
    return bad


def check_module(t2nt, nasm, asm, tmp, name, want):
    dst = tmp / (name + ".nasm")
    file, _, symbol = name.partition("+")
    rc, msg = run(t2nt, asm / (file + ".ASM"), dst)
    if rc != 0:
        return f"{name}: t2nt exit {rc}: {msg.strip()}"
    got, errors = assemble(nasm, dst, "obj", symbol)
    if got is None:
        return f"{name}: NASM: {errors[:3]}"
    if fingerprint(Omf(got)) != want:
        return f"{name}: not the code that was compared with ml.exe"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("t2nt")
    ap.add_argument("--nasm", default="nasm")
    ap.add_argument("--modules", type=pathlib.Path, help="DNR's src/asm directory")
    a = ap.parse_args()
    t2nt = pathlib.Path(a.t2nt).resolve()
    failures, count = [], len(CASES)
    with tempfile.TemporaryDirectory() as d, concurrent.futures.ThreadPoolExecutor(4) as pool:
        tmp = pathlib.Path(d)
        jobs = [pool.submit(check_case, t2nt, a.nasm, tmp, n, c) for n, c in enumerate(CASES)]
        if a.modules:
            known = json.loads((pathlib.Path(__file__).parent / "modules.json").read_text())
            count += len(known)
            jobs += [pool.submit(check_module, t2nt, a.nasm, a.modules, tmp, n, w) for n, w in known.items()]
        failures = [r for r in (j.result() for j in jobs) if r] + check_cli(t2nt, tmp)
    for f in failures:
        print("FAIL", f)
    print(f"{count} cases and the command line checked, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
