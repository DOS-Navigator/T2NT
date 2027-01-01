#!/usr/bin/env python3
"""Compare t2nt + NASM with Microsoft's ml.exe on DOS Navigator's modules.

    python tests/against_ml.py <t2nt> <ml.exe> <DNR/src/asm> [--nasm N] [--ndisasm N] [-v]
                               [--record]

TASM does not run on 64-bit Windows, but ml.exe still writes 16-bit OMF and
reads nearly the same language. The few TASM-only spellings are rewritten here
by regular expressions, on purpose without any code of t2nt. Both object files
are taken apart: every segment is compared instruction by instruction, and so
is every address the linker has to fill in, with its target.

Allowed differences are those that do not change what the program does: two
encodings of one instruction; the frames of procedures with arguments, which
each assembler writes its own way; and OFFSET in a grouped segment, which
MASM 5.1 counts from the segment and NASM from the group (shown with -v).
--record stores the digests run_tests.py checks where there is no ml.exe.
"""
import argparse
import concurrent.futures
import difflib
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import tempfile

# NAME+SYMBOL: assembled with SYMBOL defined, which selects other code
MODULES = "CPUTYPE DN FORMAT GETCPU LZWC2 LZWD2 SYSINT SYSINT+_DPMI_ UUE2INC VGA33 _MHZ".split()
IDEAL = {"_MHZ", "LZWC2", "UUE2INC"}
FLAT = {"DN", "VGA33"}                                 # .COM images: compare -f bin as well


# ------------------------------------------------------------------ TASM -> ml

def split_comment(line):
    quote = None
    for i, c in enumerate(line):
        if quote:
            quote = None if c == quote else quote
        elif c in "'\"":
            quote = c
        elif c == ";":
            return line[:i], line[i:]
    return line, ""


def scope_labels(lines):
    """@@x means a new label after every `name:` and PROC."""
    out, scope = [], 0
    for line in lines:
        code, rest = split_comment(line)
        if re.match(r"\s*(?!@@)[\w@?$]+:(?!\s*\[)", code) or re.search(r"\bproc\b", code, re.I):
            scope += 1
        out.append(re.sub(r"@@(\w+)", lambda m: f"L{scope}_{m[1]}", code) + rest)
    return out


def ideal_operand(m):
    """[word ptr es:di+2] -> word ptr es:[di+2]"""
    size, seg, rest = m[1] or "", m[2] or "", m[3]
    return f"{size} {seg}[{rest}]"


def from_ideal(lines):
    out, procs, uses = [], [], ""
    for line in lines:
        code, _ = split_comment(line)
        code = code.rstrip()
        m = re.match(r"\s*(proc|endp|segment|ends|macro|label)\b\s*([\w@]*)\s*(.*)", code, re.I)
        if m and m[1].lower() in ("endp", "ends"):
            name = m[2] or procs[-1]
            if m[1].lower() == "endp":
                procs = [p for p in procs if p.lower() != name.lower()]
            code = f"{name} {m[1]}"
        elif m:
            if m[1].lower() == "proc":
                procs.append(m[2])
            code = f"{m[2]} {m[1]} {m[3]}"
        if re.search(r"\bdb\b", code, re.I):                     # strings hold brackets too
            out.append(code)
            continue
        code = re.sub(r"\[\s*((?:word|byte|dword) ptr)?\s*(\w\w:)?([^\]]+)\]", ideal_operand, code, flags=re.I)
        code = re.sub(r"\b(push|pop)\s+(\w\w)\s+(\w\w)$", r"\1 \2\n \1 \3", code, flags=re.I)
        code = re.sub(r"segcs\s+xlat", "xlat byte ptr cs:[bx]", code, flags=re.I)
        code = re.sub(r"segcs\s+rep", "db 2Eh\n rep", code, flags=re.I)
        out.append(code)
    text = "\n".join(out)
    # `proc p near / uses r / local l:t / arg a:t` is one PROC line to ml
    def frame(m):
        uses = re.search(r"^\s*uses\s+(.*)$", m[2], re.M | re.I)
        args = re.search(r"^\s*arg\s+(.*)$", m[2], re.M | re.I)
        local = re.search(r"^\s*local\s+(.*)$", m[2], re.M | re.I)
        s = f"{m[1]} PROC NEAR PASCAL"
        s += f" USES {uses[1]}" if uses else ""
        s += f", {args[1]}" if args else ""
        return s + (f"\n LOCAL {local[1]}" if local else "") + "\n"
    text = re.sub(r"^(\w+) proc near\n((?:\s*(?:uses|local|arg)\s.*\n)+)", frame, text, flags=re.M | re.I)
    return text.split("\n")


def for_ml(name, text):
    text = text.replace("\r", "").replace("\x1a", "")
    text = re.split(r"^\s*end\b(?!\w)", text, flags=re.M | re.I)[0] + "\n"
    lines = text.split("\n")
    if name not in ("DN", "VGA33", "GETCPU"):
        lines = scope_labels(lines)
    drop = r"\s*(title|locals|jumps|smart|ideal|p8086|\.186|p386)\b"
    head = ["option casemap:all", ".386", "option segment:use16"]
    if name in IDEAL:
        lines = from_ideal(lines)
        model = {"_MHZ": ".model small\n.386\n.code", "UUE2INC": ".model small\n.386\n.code"}.get(name, "")
        lines = [re.sub(r"^\s*model\s+\w+", lambda _: model, x, flags=re.I) for x in lines]
        drop = drop[:-3] + r"|codeseg|\.386)\b" if model else drop
        head = ["option casemap:all"] if model else head
    lines = [x for x in lines if not re.match(drop, x, re.I)]
    text = "\n".join(lines)
    if name == "CPUTYPE":
        text = re.sub(r"\bCPUID\b", "CPU_ID", text)
    if name == "SYSINT":
        text = re.sub(r"DS:WORD PTR \[", "WORD PTR DS:[", text)
        text = text.replace("OFFSET CS:", "OFFSET ")
    if name == "FORMAT":                                 # words ml reserves
        text = re.sub(r"\b(Format|Buffer|Params)\b(?!_)", r"\1_", text)
    if name == "DN":
        head = []
    if name in ("VGA33", "GETCPU", "CPUTYPE"):
        head = []
    start = "start" if name == "DN" else ("b" if name == "VGA33" else "")
    return "\n".join(head) + "\n" + text + f"\nend {start}\n"


# ------------------------------------------------------------------ OMF

class Omf:
    """Segments as byte images plus their relocations."""

    def __init__(self, data):
        self.names, self.segs, self.groups, self.ext = [""], [None], [None], [""]
        self.publics, self.entry = {}, None
        self.data, self.fix, self.lens, self.frames = {}, {}, {}, {}
        self.threads = {}
        pos, last = 0, None
        while pos < len(data):
            kind, size = data[pos], int.from_bytes(data[pos + 1:pos + 3], "little")
            rec = data[pos + 3:pos + 2 + size]
            pos += 3 + size
            self.p, self.r, wide = 0, rec, kind & 1
            kind &= 0xFE
            if kind == 0x96:
                while self.p < len(rec):
                    self.names.append(self.string())
            elif kind == 0x98:
                acbp = self.byte()
                frame = None
                if acbp >> 5 == 0:
                    frame = self.num(2)
                    self.byte()
                length = self.num(4 if wide else 2)
                name, cls = self.names[self.index()], self.names[self.index()]
                self.segs.append(name.upper())
                self.lens[name.upper()] = length
                self.data[name.upper()] = bytearray(length)
                self.fix[name.upper()] = {}
                self.attr = getattr(self, "attr", {})
                self.attr[name.upper()] = (acbp >> 5, acbp >> 2 & 7, cls.upper(), acbp & 1, frame)
            elif kind == 0x9A:
                name, members = self.names[self.index()], []
                while self.p < len(rec):
                    self.byte()
                    members.append(self.segs[self.index()])
                self.groups.append((name.upper(), members))
            elif kind == 0x8C:
                while self.p < len(rec):
                    self.ext.append(self.string().upper())
                    self.index()
            elif kind in (0x90, 0xB6):
                self.index()
                seg = self.index()
                if seg == 0:
                    self.num(2)
                while self.p < len(rec):
                    n = self.string().upper()
                    self.publics[n] = (self.segs[seg], self.num(4 if wide else 2))
                    self.index()
            elif kind in (0xA0, 0xA2):
                seg = self.segs[self.index()]
                off = self.num(4 if wide else 2)
                body = rec[self.p:] if kind == 0xA0 else self.blocks(wide, len(rec))
                self.data[seg][off:off + len(body)] = body
                last = (seg, off, body)
            elif kind == 0x9C:
                self.fixups(last, wide)
            elif kind == 0x8A and len(rec) > 1 and rec[0] & 0x40:
                self.byte()
                self.disp = 4 if wide else 2
                self.entry = self.target(self.byte())

    def byte(self):
        self.p += 1
        return self.r[self.p - 1]

    def num(self, n):
        self.p += n
        return int.from_bytes(self.r[self.p - n:self.p], "little")

    def index(self):
        b = self.byte()
        return (b & 0x7F) << 8 | self.byte() if b & 0x80 else b

    def string(self):
        n = self.byte()
        self.p += n
        return self.r[self.p - n:self.p].decode("latin-1")

    def blocks(self, wide, end):
        def block():
            repeat, count = self.num(4 if wide else 2), self.num(2)
            if count == 0:
                n = self.byte()
                self.p += n
                body = self.r[self.p - n:self.p]
            else:
                body = b"".join(block() for _ in range(count))
            return body * repeat
        out = b""
        while self.p < end:
            out += block()
        return out

    def target(self, fd):
        def datum(method):
            i = self.index() if method < 4 else None
            return {0: lambda: ("seg", self.segs[i]), 1: lambda: ("grp", self.groups[i][0]),
                    2: lambda: ("ext", self.ext[i])}.get(method, lambda: ("F%d" % method, None))()
        if fd & 0x80:
            frame = self.threads[("F", fd >> 4 & 3)]
        else:
            frame = datum(fd >> 4 & 7)
        t = self.threads[("T", fd & 3)] if fd & 8 else datum(fd & 3)
        return frame, t, 0 if fd & 4 else self.num(self.disp)

    def fixups(self, last, wide):
        seg, base, body = last
        self.disp = 4 if wide else 2
        while self.p < len(self.r):
            b = self.byte()
            if not b & 0x80:                              # THREAD
                method, key = b >> 2 & 7, ("F" if b & 0x40 else "T", b & 3)
                if key[0] == "T":
                    method &= 3
                i = self.index() if method < 4 else None
                self.threads[key] = {0: lambda: ("seg", self.segs[i]), 1: lambda: ("grp", self.groups[i][0]),
                                     2: lambda: ("ext", self.ext[i])}.get(
                                         method, lambda: ("F%d" % method, None))()
                continue
            off = (b & 3) << 8 | self.byte()
            frame, target, disp = self.target(self.byte())
            kind = b >> 2 & 15
            size = {1: 2, 2: 2, 3: 4, 5: 2, 9: 4, 11: 6, 13: 4}[kind]
            at = base + off
            here = int.from_bytes(body[off:off + min(size, 2)], "little") if kind != 2 else 0
            image = self.data[seg]
            image[at:at + size] = bytes(size)
            rel = "" if b & 0x40 else "self-relative "
            kind = 1 if kind == 5 else kind
            if kind == 2 and target[0] == "seg" and frame[0] == "grp":
                target = frame                            # the base of the group
            self.fix[seg][at] = (rel + {1: "offset", 2: "base", 3: "pointer"}.get(kind, str(kind)),
                                 target[1], (here + disp) & 0xFFFF if kind != 2 else 0)
            if kind in (1, 3):
                # F5 is "the frame of the target", F4 "of this place"
                self.frames[(seg, at)] = {"F5": target, "F4": ("seg", seg)}.get(frame[0], frame)


def fingerprint(omf):
    """Digest of code, data and relocations, without NASM's version or file names."""
    parts = [s.encode() + bytes(omf.data[s]) + repr(sorted(omf.fix[s].items())).encode() for s in sorted(omf.data)]
    rest = (sorted(omf.publics.items()), sorted(omf.frames.items()), omf.groups, omf.entry)
    return hashlib.sha256(b"".join(parts) + repr(rest).encode()).hexdigest()


# ------------------------------------------------------------------ comparison

def disassemble(ndisasm, tmp, name, image, fix):
    src = tmp / (name + ".img")
    src.write_bytes(bytes(image))
    out = subprocess.run([ndisasm, "-b", "16", str(src)], capture_output=True, text=True).stdout
    rows = []
    for line in out.splitlines():
        m = re.match(r"([0-9A-F]{8})\s+([0-9A-F]+)\s+(.*)", line)
        if not m:
            if rows and (more := re.match(r"\s+-([0-9A-F]+)", line)):
                rows[-1][1] += len(more[1]) // 2
            continue
        rows.append([int(m[1], 16), len(m[2]) // 2, m[3]])
    text = []
    for at, size, insn in rows:
        insn = re.sub(r"\b(byte|word|dword) \+", "", insn)          # short form of a number
        insn = re.sub(r"\b(strict|short|near) ", "", insn)
        insn = re.sub(r"(xchg|test) (\w+),(\w+)$", lambda m: f"{m[1]} {','.join(sorted(m.groups()[1:]))}", insn)
        links = [f" <{k} {t}+{d:X}>" for a, (k, t, d) in sorted(fix.items()) if at <= a < at + size]
        text.append((at, insn + "".join(links)))
    return text


def relative(rows):
    """Jump targets as row numbers, so that a longer frame does not shift them."""
    index = {at: n for n, (at, _) in enumerate(rows)}
    out = []
    for n, (at, insn) in enumerate(rows):
        m = re.match(r"(j\w+|loop\w*|call) 0x([0-9a-f]+)$", insn)
        if m and int(m[2], 16) in index:
            insn = f"{m[1]} row{index[int(m[2], 16)] - n:+}"
        out.append(insn)
    return out


def compare_frames(data1, fix1, rows1, data2, fix2, rows2):
    """ml and t2nt enter and leave a procedure with other instructions.

    `leave` is `mov sp,bp` and `pop bp`; where a procedure has no locals SP
    equals BP already. The one local byte may take either half of its word.
    Everything else has to match: the code row by row, the tables behind it
    byte by byte, and each address by its place in those tables.
    """
    def parts(data, fix, rows):
        table = min(d for k, _, d in fix.values() if k == "offset")
        code = relative([(at, insn) for at, insn in rows if at < table])
        code = [re.sub(r"offset \w+\+([0-9A-F]+)", lambda m: f"table+{int(m[1], 16) - table}", c) for c in code]
        out = []
        for c in code:
            c = c.replace("add sp,0xfffffffffffffffe", "sub sp,0x2").replace("[bp-0x1]", "[bp-0x2]")
            c = re.sub(r"row[+-]\d+", "row", c) if c.startswith("call") else c
            if c == "pop bp":
                if out and out[-1] == "mov sp,bp":
                    out.pop()
                c = "leave"
            out.append(c)
        return out, bytes(data[table:])
    (code1, table1), (code2, table2) = parts(data1, fix1, rows1), parts(data2, fix2, rows2)
    bad = [f"ml {code1[i1:i2]} t2nt {code2[j1:j2]}"
           for op, i1, i2, j1, j2 in difflib.SequenceMatcher(None, code1, code2, False).get_opcodes()
           if op != "equal"]
    return bad + (["the tables differ"] if table1 != table2 else [])


def run(*args, cwd=None):
    r = subprocess.run([str(a) for a in args], capture_output=True, cwd=cwd, timeout=60)
    return r.returncode, (r.stdout + r.stderr).decode("latin-1")


def check(variant, a, root):
    name, _, symbol = variant.partition("+")
    tmp = root / variant
    tmp.mkdir()
    source = (a.asm / (name + ".ASM")).read_bytes().decode("latin-1")
    log, ok = [], True
    (tmp / "ml.asm").write_bytes(for_ml(name, source).encode("latin-1"))
    rc, msg = run(a.ml, "/nologo", "/c", "/omf", "/Zm", *(["/D" + symbol] if symbol else []), "/Foml.obj", "/Ta", "ml.asm", cwd=tmp)
    if rc:
        return variant, False, ["ml: " + x for x in msg.splitlines()[:12]], ""
    nasm_file = tmp / (name + ".nasm")
    rc, msg = run(a.t2nt, a.asm / (name + ".ASM"), nasm_file)
    if rc:
        return variant, False, ["t2nt: " + msg], ""
    rc, msg = run(a.nasm, *(["-d" + symbol] if symbol else []), "-f", "obj", "-o", tmp / "nasm.obj", nasm_file)
    if rc:
        return variant, False, ["nasm: " + msg], ""
    ref, got = Omf((tmp / "ml.obj").read_bytes()), Omf((tmp / "nasm.obj").read_bytes())

    def note(text, bad=True):
        nonlocal ok
        ok = ok and not bad
        if bad or a.verbose:
            log.append(("" if bad else "  (allowed) ") + text)

    rename = {"CODE": "_TEXT"} if name == "UUE2INC" else {}
    for seg in sorted(s for s in got.data if got.lens[s]):
        other = rename.get(seg, seg)
        if other not in ref.data:
            note(f"segment {seg} is not in the reference")
            continue
        x = disassemble(a.ndisasm, tmp, "ref_" + seg, ref.data[other], ref.fix[other])
        y = disassemble(a.ndisasm, tmp, "got_" + seg, got.data[seg], got.fix[seg])
        rx, ry = [t for _, t in x], [t for _, t in y]
        if rename:
            rx = [re.sub(r" _TEXT\+", " CODE+", t) for t in rx]
        if not rename:
            odd = {(ref.frames[k], got.frames[k]) for k in got.frames
                   if k[0] == seg and k in ref.frames and ref.frames[k] != got.frames[k]}
            for r, g in sorted(odd):
                # MASM 5.1 counts OFFSET x from the segment of x even in a group
                quirk = r[0] == "seg" and g[0] == "grp" and (g[1], [r[1]]) in got.groups
                note(f"{seg}: addresses count from {g}, in ml from {r}", not quirk)
        if rx == ry:
            log.append(f"  {seg}: {len(ry)} instructions, {len(got.fix[seg])} linker addresses: the same")
            continue
        if name == "UUE2INC":
            bad = compare_frames(ref.data[other], ref.fix[other], x, got.data[seg], got.fix[seg], y)
            for t in bad:
                note(f"{seg}: {t}")
            if not bad:
                log.append(f"  {seg}: {len(ry)} instructions and the data: the same but for the frames")
            continue
        rx, ry = relative(list(zip([p for p, _ in x], rx))), relative(list(zip([p for p, _ in y], ry)))
        same = 0
        for op, i1, i2, j1, j2 in difflib.SequenceMatcher(None, rx, ry, False).get_opcodes():
            if op == "equal":
                same += i2 - i1
            else:
                note(f"{seg}+{y[j1][0] if j1 < len(y) else 0:X}: ml {rx[i1:i2]} t2nt {ry[j1:j2]}")
        log.append(f"  {seg}: {same} of {len(ry)} instructions the same")
    for seg in sorted(s for s in ref.data if ref.lens[s]):
        if seg not in got.data and seg not in rename.values():
            note(f"segment {seg} is missing")
    for n in sorted(set(ref.publics) | set(got.publics)):
        r, g = ref.publics.get(n), got.publics.get(n)
        if r != g and not (rename and r and g):
            note(f"public {n}: ml {r} t2nt {g}")
    if got.groups[1:] != ref.groups[1:] and name not in ("DN", "VGA33", "_MHZ", "UUE2INC"):
        note(f"groups: ml {ref.groups[1:]} t2nt {got.groups[1:]}")
    if name in FLAT and ref.entry and got.entry and ref.entry[1:] != got.entry[1:]:
        note(f"entry point: ml {ref.entry} t2nt {got.entry}")
    if name in FLAT:
        rc, msg = run(a.nasm, "-f", "bin", "-o", tmp / "flat.com", nasm_file)
        seg = "_TEXT"
        image = bytearray(got.data[seg])
        for at, (_, _, value) in got.fix[seg].items():
            image[at:at + 2] = value.to_bytes(2, "little")
        flat = (tmp / "flat.com").read_bytes() if rc == 0 else b""
        if flat != bytes(image[0x100:]):
            note(f"-f bin differs from -f obj ({len(flat)} and {len(image) - 0x100} bytes) {msg[:200]}")
        else:
            log.append(f"  -f bin: {len(flat)} bytes, the same code")
    return variant, ok, log, fingerprint(got)


def check_expected(n, case, a, root):
    """Does ml.exe give the bytes run_tests.py expects for a small case?"""
    from run_tests import HEAD, TAIL
    name, body, want = case
    tmp = root / f"case{n}"
    tmp.mkdir()
    (tmp / "c.asm").write_bytes((HEAD + body + TAIL).encode("latin-1"))
    rc, _ = run(a.ml, "/nologo", "/c", "/omf", "/Zm", "/Foc.obj", "/Ta", "c.asm", cwd=tmp)
    if rc:
        return name, "not MASM"
    omf = Omf((tmp / "c.obj").read_bytes())
    image = bytearray(omf.data["CODE"])
    for at, (_, _, value) in omf.fix["CODE"].items():
        image[at:at + 2] = value.to_bytes(2, "little")
    if want is None:
        return name, "ml accepts: " + image.hex()
    want = bytes.fromhex(want)
    return name, "same" if image == want else f"ml {image.hex()} expected {want.hex()}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("t2nt", type=lambda s: pathlib.Path(s).resolve())
    ap.add_argument("ml", type=pathlib.Path)
    ap.add_argument("asm", type=lambda s: pathlib.Path(s).resolve())
    ap.add_argument("--nasm", default="nasm")
    ap.add_argument("--ndisasm", default="ndisasm")
    ap.add_argument("--record", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--only", nargs="*", default=MODULES)
    ap.add_argument("--keep", type=pathlib.Path, help="leave the files in this new directory")
    ap.add_argument("--cases", action="store_true", help="check the cases of run_tests.py instead")
    a = ap.parse_args()
    if a.cases:
        sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
        from run_tests import CASES
        with tempfile.TemporaryDirectory() as d, concurrent.futures.ThreadPoolExecutor(4) as pool:
            jobs = [pool.submit(check_expected, n, c, a, pathlib.Path(d)) for n, c in enumerate(CASES)]
            results = [j.result() for j in jobs]
        for name, text in results:
            if text != "same":
                print(f"{name}: {text}")
        print(f"{sum(t == 'same' for _, t in results)} of {len(results)} cases checked equal")
        return 0
    good, digests = 0, {}
    with tempfile.TemporaryDirectory() as d, concurrent.futures.ThreadPoolExecutor(4) as pool:
        root = a.keep or pathlib.Path(d)
        root.mkdir(exist_ok=True)
        for name, ok, log, dig in pool.map(lambda n: check(n, a, root), a.only):
            print(f"{name}: {'ok' if ok else 'DIFFERENT'}")
            for x in log:
                print("  ", x)
            good += ok
            digests[name] = dig
    print(f"{good} of {len(a.only)} modules agree with ml.exe")
    if a.record and good == len(MODULES):
        (pathlib.Path(__file__).parent / "modules.json").write_text(json.dumps(digests, indent=1) + "\n")
    return 0 if good == len(a.only) else 1


if __name__ == "__main__":
    sys.exit(main())
