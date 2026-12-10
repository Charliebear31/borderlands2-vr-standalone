# 64-bit copy of fgm/tools/pc2c.py for Borderlands2VR.exe (x86-64): addresses are 64-bit, guest\n# address = host address (bl2vr/rt/cpu.h), RAX..R15 promoted as 8-byte locals, no x87 slots.\n# Translates Ghidra p-code (ExportPcode.java output) into C: one C function per x86 function.
# usage: python pc2c.py <pcode dir> <funcs.tsv> <indirect.tsv> <out dir> [--only addr,addr,...] [--noflagdce]
# Output: gen_NNN.c (about PER functions each), gen.h (prototypes), gen_table.c (address -> function).
# The generated code only needs bl2vr/rt/cpu.h.
import sys, os, re, collections

PER = 250
TABLE = 'gen_table'
# --reloc <pe file> <new base>: a DLL translated at a base other than its preferred one.
# Ghidra rebased the addresses but not the instruction bytes, so absolute addresses in
# instructions still hold the preferred-base values. Like the Windows loader, every value at a
# relocation site is shifted by (new base - preferred base): constants and direct memory
# operands of an instruction that covers a site, when they equal the dword stored there.
RELOC_SITES = {}      # new-base address of a relocation site -> original 32-bit value
RELOC_DELTA = 0

def load_relocs(path, newbase):
    import struct
    b = open(path, 'rb').read()
    pe = struct.unpack_from('<I', b, 0x3c)[0]
    nsec = struct.unpack_from('<H', b, pe + 6)[0]
    optsz = struct.unpack_from('<H', b, pe + 20)[0]
    opt = pe + 24
    base = struct.unpack_from('<Q', b, opt + 24)[0]           # PE32+ ImageBase
    secs = []
    for i in range(nsec):
        o = opt + optsz + 40 * i
        vs, va, rs, ra = struct.unpack_from('<IIII', b, o + 8)
        secs.append((va, max(vs, rs), ra, rs))
    def off(rva):
        for va, sz, ra, rs in secs:
            if va <= rva < va + sz:
                return rva - va + ra if rva - va < rs else None
        return None
    rrva, rsz = struct.unpack_from('<II', b, opt + 112 + 8 * 5)   # PE32+ data directories at +112
    sites = {}
    p, end = off(rrva), off(rrva) + rsz
    while p < end:
        page, size = struct.unpack_from('<II', b, p)
        if not size: break
        for k in range((size - 8) // 2):
            e = struct.unpack_from('<H', b, p + 8 + 2 * k)[0]
            if e >> 12 == 10:                                   # IMAGE_REL_BASED_DIR64
                rva = page + (e & 0xfff)
                o = off(rva)
                if o is not None:
                    sites[newbase + rva] = struct.unpack_from('<Q', b, o)[0]
        p += size
    return sites, newbase - base
OVERRIDES = set()  # --overrides file: function entries the host can replace (one hex address per line, # comments)
BREAK = None     # --break sar: translate arithmetic right shift as logical (to prove the tests can fail)
FLAG_LO, FLAG_HI = 0x200, 0x20b          # CF..OF, one byte each
PROMOTE = True   # registers as C locals inside each function (Gen.promote); --nopromote for trace builds
CTRL = {'BRANCH', 'CBRANCH', 'BRANCHIND', 'CALL', 'CALLIND', 'RETURN', 'CALLOTHER'}
ITYPE = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}
STYPE = {1: 'int8_t', 2: 'int16_t', 4: 'int32_t', 8: 'int64_t'}


def ctype(size):
    if size in ITYPE: return ITYPE[size]
    if size == 10: return 'double'
    if size == 16: return 'u128'
    return None


class V:
    __slots__ = ('sp', 'off', 'size')

    def __init__(self, s):
        sp, off, size = s.split(':')
        self.sp, self.off, self.size = sp, int(off, 16), int(size)

    def key(self): return (self.sp, self.off, self.size)


class Unsup(Exception):
    pass


class Fn:
    def __init__(self, entry, name):
        self.entry, self.name = entry, name
        self.ins = []            # [addr, length, text, [ops]]


RELOC_FIXED = [0]

def parse(path, only):
    cur = None
    rvals = ()
    def fix(v):
        # a direct memory operand (space m) is an address whatever its access size (MOV AL,[g]
        # is a 1-byte access to a relocated address); a constant (space c) only when it is a dword
        # x64: a relocated operand is a 64-bit constant (mov r64, imm64) or an absolute moffs address
        if rvals and ((v.sp == 'm') or (v.sp == 'c' and v.size == 8)) and v.off in rvals:
            v.off = (v.off + RELOC_DELTA) & 0xffffffffffffffff
            RELOC_FIXED[0] += 1
        return v
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            t = line[0]
            if t == 'F' and line[1] == ' ':
                if cur: yield cur          # (False = a function --only leaves out)
                p = line.split()
                e = int(p[1], 16)
                cur = Fn(e, p[2]) if (only is None or e in only) else False
            elif cur is False:
                continue
            elif t == 'I' and line[1] == ' ':
                p = line.rstrip('\n').split(' ', 3)
                a, ln = int(p[1], 16), int(p[2])
                cur.ins.append([a, ln, p[3] if len(p) > 3 else '', []])
                rvals = {RELOC_SITES[s] for s in range(a, a + ln) if s in RELOC_SITES} if RELOC_SITES else ()
            else:
                p = line.split()
                cur.ins[-1][3].append((p[0], None if p[1] == '_' else fix(V(p[1])), [fix(V(x)) for x in p[2:]]))
    if cur: yield cur


class Gen:
    def __init__(self, entries, switches, userops, flagdce):
        self.entries, self.switches, self.userops, self.flagdce = entries, switches, userops, flagdce
        self.unsup = collections.Counter()
        self.pmap, self.slots, self.sbit, self.top, self.cur_d = {}, [], {}, 'c->top', 0

    # ---- varnode access -------------------------------------------------
    def rd(self, v):
        t = ctype(v.size)
        if t is None: raise Unsup('size%d' % v.size)
        if v.sp == 'c':
            if v.size == 8: return '0x%xULL' % v.off
            if v.size in (1, 2, 4): return '((%s)0x%xu)' % (t, v.off & ((1 << (8 * v.size)) - 1))
            if v.size == 16: return 'u128_lo(0x%xULL)' % v.off
            raise Unsup('const%d' % v.size)
        if v.sp == 'r':
            p = self.pmap.get((v.off, v.size))
            if p: return p
            return 'R%d(0x%x)' % (v.size, v.off)
        if v.sp == 'm':
            return 'M%d(0x%xULL)' % (v.size, v.off)
        if v.sp == 'u':
            return self.uname(v)
        raise Unsup('space_' + v.sp)

    def uname(self, v):
        k = (v.off, v.size)
        if k in self.uscalar: return 'u%x_%d' % k
        base = self.ucluster[k]
        return '(*(%s*)(ub%x+%d))' % (ctype(v.size), base, v.off - base)

    def fl(self, v):      # value as a C floating expression
        if v.size == 4: return 'F4(%s)' % self.rd(v)
        if v.size == 8: return 'F8(%s)' % self.rd(v)
        if v.size == 10: return self.rd(v)
        raise Unsup('float%d' % v.size)

    def wfl(self, out, expr):
        if out.size == 4: return '%s = B4((float)(%s));' % (self.rd(out), expr)
        if out.size == 8: return '%s = B8((double)(%s));' % (self.rd(out), expr)
        if out.size == 10: return '%s = (double)(%s);' % (self.rd(out), expr)
        raise Unsup('float%d' % out.size)

    def stack_insn(self):
        t = self.cur_txt.upper()
        if '[RSP' in t: return True
        mn = t.split(' ', 1)[0]
        return '[' not in t and mn in ('PUSH', 'POP', 'CALL', 'RET', 'PUSHFQ', 'POPFQ', 'LEAVE')

    # absolute-address globals (ram varnodes, rd() 'm' space): the same ordered access
    MSTORE = re.compile(r'^M(\d+)\((0x[0-9a-f]+ULL)\) = ([^;]*);$')
    MLOAD = re.compile(r'\bM(\d+)\((0x[0-9a-f]+ULL)\)')
    def order_globals(self, s):
        if 'M' not in s: return s
        mm = self.MSTORE.match(s)
        if mm: s = 'ST%s(%s, %s);' % (mm.group(1), mm.group(2), mm.group(3))
        return self.MLOAD.sub(r'LD\1(\2)', s)

    # ---- one op ----------------------------------------------------------
    def op(self, f, addr, idx, o, nxt):
        m, out, a = o
        rd, T = self.rd, ITYPE
        if m == 'COPY':
            if out.size != a[0].size: raise Unsup('copysize')
            # Ghidra's x87 model moves values between ST0..ST7 and has no stack-top field.
            # Count pushes (ST7 <- ST6) and pops (ST6 <- ST7) so FNSTSW returns the real TOP bits.
            if out.sp == 'r' and a[0].sp == 'r' and out.size == 10:
                if (out.off, a[0].off) == (0x1170, 0x1160):
                    return '%s = %s; %s = (%s - 1) & 7;' % (rd(out), rd(a[0]), self.top, self.top)
                if (out.off, a[0].off) == (0x1160, 0x1170):
                    return '%s = %s; %s = (%s + 1) & 7;' % (rd(out), rd(a[0]), self.top, self.top)
            if a[0].sp == 'r' and a[0].off == 0x10a2 and a[0].size == 2:
                # low 6 bits: the sticky x87 exception flags. Ghidra does not model them; in a
                # running game they are all long since set (they are never cleared), so report that.
                return '%s = (uint16_t)(R2(0x10a2) | (%s << 11) | 0x3f);' % (rd(out), self.top)
            return '%s = %s;' % (rd(out), rd(a[0]))
        # x86 memory order on arm64: LD/ST (rt/cpu.h) are acquire loads / release stores there,
        # plain on x64. Stack accesses (the instruction's operand is [RSP...], or push/pop/call/
        # ret) are this thread's own and stay plain M.
        if m == 'LOAD':
            if out.size == 10: return '%s = ld80(MEM(%s));' % (rd(out), rd(a[1]))
            return '%s = %s%d(%s);' % (rd(out), 'M' if self.stack_insn() else 'LD', out.size, rd(a[1]))
        if m == 'STORE':
            if a[2].size == 10: return 'st80(MEM(%s), %s);' % (rd(a[1]), rd(a[2]))
            if ctype(a[2].size) is None: raise Unsup('size%d' % a[2].size)
            if self.stack_insn(): return 'M%d(%s) = %s;' % (a[2].size, rd(a[1]), rd(a[2]))
            return 'ST%d(%s, %s);' % (a[2].size, rd(a[1]), rd(a[2]))
        if m in ('INT_AND', 'INT_OR', 'INT_XOR') and out.size == 16:
            return '%s = u128_%s(%s, %s);' % (rd(out), m[4:].lower(), rd(a[0]), rd(a[1]))
        if m in ('INT_EQUAL', 'INT_NOTEQUAL') and a[0].size == 16:
            return '%s = %su128_eq(%s, %s);' % (rd(out), '!' if m == 'INT_NOTEQUAL' else '', rd(a[0]), rd(a[1]))
        if m in ('INT_LEFT', 'INT_RIGHT') and out.size == 16:
            return '%s = u128_%s(%s, %s);' % (rd(out), 'shl' if m == 'INT_LEFT' else 'shrv', rd(a[0]), rd(a[1]))
        if m in ('INT_DIV', 'INT_REM', 'INT_SDIV', 'INT_SREM') and out.size == 16:
            # x64 DIV/IDIV r64: RDX:RAX / r64 (the operands arrive extended to 16 bytes)
            return '%s = u128_%s(c, %s, %s);' % (rd(out), m[4:].lower(), rd(a[0]), rd(a[1]))
        if m in ('INT_ADD', 'INT_SUB', 'INT_MULT') and out.size == 16:
            # x64 MUL/IMUL r64: 128-bit product of zero/sign-extended operands (RDX:RAX)
            return '%s = u128_%s(%s, %s);' % (rd(out), m[4:].lower(), rd(a[0]), rd(a[1]))
        if out is not None and out.size == 16 and m != 'CALLOTHER':
            if m == 'INT_ZEXT' and a[0].size in T: return '%s = u128_lo(%s);' % (rd(out), rd(a[0]))
            if m == 'INT_SEXT' and a[0].size in T: return '%s = u128_sx((int64_t)(%s)%s);' % (rd(out), STYPE[a[0].size], rd(a[0]))
            if m == 'INT_NEGATE': return '%s = u128_not(%s);' % (rd(out), rd(a[0]))
            raise Unsup(m + '16')
        if m in ('INT_ADD', 'INT_SUB', 'INT_MULT', 'INT_AND', 'INT_OR', 'INT_XOR'):
            c = {'INT_ADD': '+', 'INT_SUB': '-', 'INT_MULT': '*', 'INT_AND': '&', 'INT_OR': '|', 'INT_XOR': '^'}[m]
            return '%s = (%s)(%s %s %s);' % (rd(out), T[out.size], rd(a[0]), c, rd(a[1]))
        if m in ('INT_EQUAL', 'INT_NOTEQUAL', 'INT_LESS', 'INT_LESSEQUAL'):
            if a[0].size not in T: raise Unsup(m + str(a[0].size))
            c = {'INT_EQUAL': '==', 'INT_NOTEQUAL': '!=', 'INT_LESS': '<', 'INT_LESSEQUAL': '<='}[m]
            return '%s = %s %s %s;' % (rd(out), rd(a[0]), c, rd(a[1]))
        if m in ('INT_SLESS', 'INT_SLESSEQUAL'):
            s = STYPE[a[0].size]
            return '%s = (%s)%s %s (%s)%s;' % (rd(out), s, rd(a[0]), '<' if m == 'INT_SLESS' else '<=', s, rd(a[1]))
        if m == 'INT_ZEXT':
            if a[0].size not in T: raise Unsup('zext%d' % a[0].size)
            return '%s = (%s)%s;' % (rd(out), T[out.size], rd(a[0]))
        if m == 'INT_SEXT':
            return '%s = (%s)(%s)%s;' % (rd(out), T[out.size], STYPE[a[0].size], rd(a[0]))
        if m == 'INT_CARRY':
            return '%s = (%s)(%s + %s) < %s;' % (rd(out), T[a[0].size], rd(a[0]), rd(a[1]), rd(a[0]))
        if m in ('INT_SCARRY', 'INT_SBORROW'):
            return '%s = %s%d(%s, %s);' % (rd(out), m[4:], a[0].size, rd(a[0]), rd(a[1]))
        if m == 'INT_SRIGHT' and BREAK == 'sar': m = 'INT_RIGHT'      # deliberate bug, see --break
        if m in ('INT_LEFT', 'INT_RIGHT', 'INT_SRIGHT'):
            return '%s = %s%d(%s, %s);' % (rd(out), {'INT_LEFT': 'SHL', 'INT_RIGHT': 'SHR', 'INT_SRIGHT': 'SAR'}[m],
                                           out.size, rd(a[0]), rd(a[1]))
        if m == 'INT_NEGATE': return '%s = (%s)~%s;' % (rd(out), T[out.size], rd(a[0]))
        if m == 'INT_2COMP': return '%s = (%s)(0 - %s);' % (rd(out), T[out.size], rd(a[0]))
        if m in ('INT_DIV', 'INT_REM', 'INT_SDIV', 'INT_SREM'):
            return '%s = %s%d(c, %s, %s);' % (rd(out), m[4:], out.size, rd(a[0]), rd(a[1]))
        if m == 'SUBPIECE':
            sh = a[1].off * 8
            if a[0].size == 16: return '%s = (%s)u128_shr(%s, %d);' % (rd(out), T[out.size], rd(a[0]), sh)
            if a[0].size not in T: raise Unsup('subpiece%d' % a[0].size)
            return '%s = (%s)(%s >> %d);' % (rd(out), T[out.size], rd(a[0]), sh)
        if m == 'POPCOUNT':
            return '%s = (%s)__builtin_popcountll(%s);' % (rd(out), T[out.size], rd(a[0]))
        if m == 'BOOL_NEGATE': return '%s = !%s;' % (rd(out), rd(a[0]))
        if m in ('BOOL_OR', 'BOOL_AND', 'BOOL_XOR'):
            c = {'BOOL_OR': '|', 'BOOL_AND': '&', 'BOOL_XOR': '^'}[m]
            return '%s = (%s %s %s) & 1;' % (rd(out), rd(a[0]), c, rd(a[1]))
        # ---- floating point
        if m in ('FLOAT_ADD', 'FLOAT_SUB', 'FLOAT_MULT', 'FLOAT_DIV'):
            c = {'FLOAT_ADD': '+', 'FLOAT_SUB': '-', 'FLOAT_MULT': '*', 'FLOAT_DIV': '/'}[m]
            return self.wfl(out, '%s %s %s' % (self.fl(a[0]), c, self.fl(a[1])))
        if m == 'FLOAT_NEG': return self.wfl(out, '-%s' % self.fl(a[0]))
        if m == 'FLOAT_ABS': return self.wfl(out, 'fabs(%s)' % self.fl(a[0]))
        if m == 'FLOAT_SQRT': return self.wfl(out, 'sqrt(%s)' % self.fl(a[0]))
        if m == 'ROUND':
            # rounding mode: x87 control word for x87 instructions (the classic
            # "fldcw truncate; fistp" float-to-int), MXCSR for SSE ones
            rc = 'R2(0x10a0) >> 10' if self.cur_txt.startswith('F') else 'R4(0x1094) >> 13'
            return self.wfl(out, 'rt_round(%s, %s)' % (rc, self.fl(a[0])))
        if m == 'FLOAT2FLOAT': return self.wfl(out, self.fl(a[0]))
        if m == 'INT2FLOAT': return self.wfl(out, '(%s)%s' % (STYPE[a[0].size], rd(a[0])))
        # x87 FPREM: Ghidra truncates the quotient into an 80-bit float (x87 values are doubles here)
        if m == 'TRUNC' and out.size == 10: return self.wfl(out, 'trunc(%s)' % self.fl(a[0]))
        if m == 'TRUNC': return '%s = (%s)TRUNC%d(%s);' % (rd(out), T[out.size], out.size, self.fl(a[0]))
        if m == 'FLOAT_NAN': return '%s = isnan(%s);' % (rd(out), self.fl(a[0]))
        if m in ('FLOAT_EQUAL', 'FLOAT_NOTEQUAL', 'FLOAT_LESS', 'FLOAT_LESSEQUAL'):
            c = {'FLOAT_EQUAL': '==', 'FLOAT_NOTEQUAL': '!=', 'FLOAT_LESS': '<', 'FLOAT_LESSEQUAL': '<='}[m]
            return '%s = %s %s %s;' % (rd(out), self.fl(a[0]), c, self.fl(a[1]))
        # ---- control flow
        if m in ('BRANCH', 'CBRANCH'):
            t = a[0]
            if t.sp == 'c':
                rel = t.off - (1 << (8 * t.size)) if t.off >> (8 * t.size - 1) else t.off
                j = idx + rel
                self.plabels.add((addr, j))
                go = 'goto P_%x_%d;' % (addr, j)
            else:
                go = self.jump(t.off)
            return go if m == 'BRANCH' else 'if (%s) { %s }' % (rd(a[1]), go)
        # promoted registers (see promote): written back to c->r before anything that may read
        # them there (calls, returns, jumps out), read again after anything that may change them
        S, R = self.store(self.cur_d), self.reload()
        if m == 'CALL':
            t = a[0].off
            return S + (('f_%08x(c);' % t) if t in self.entries else 'call_ind(c, 0x%xULL);' % t) + R + ' RETCHK(0x%xULL);' % nxt
        if m == 'CALLIND':
            # INT n: Ghidra models it as "call the interrupt vector, then return"; the resumed
            # code finishes this function itself, so there is no return address to check
            if self.cur_txt.startswith('INT'): return S + 'call_ind(c, %s);' % rd(a[0]) + R
            return S + 'call_ind(c, %s);' % rd(a[0]) + R + ' RETCHK(0x%xULL);' % nxt
        if m == 'BRANCHIND':
            tg = self.switches.get(addr)
            if not tg: return '{ %sjmp_ind(c, %s); return; }' % (S, rd(a[0]))
            s = 'switch (%s) {' % rd(a[0])
            for t in sorted(set(tg)):
                s += ' case 0x%xULL: %s' % (t, self.jump(t))
            return s + ' default: %sjmp_ind(c, %s); return; }' % (S, rd(a[0]))
        if m == 'RETURN': return S + 'return;'
        if m == 'CALLOTHER':
            n = self.userops.get(a[0].off, 'op%d' % a[0].off)
            if out is not None and out.size == 8 and n in ('packssdw', 'paddusw', 'paddsw', 'psubusw', 'pmulhw', 'psllw'): n += '_64'   # MMX register form
            args = ''.join(', ' + rd(x) for x in a[1:])
            if n == 'swi': call = 'co_swi(c, 0x%xULL%s)' % (addr, args)
            else: call = 'co_%s(c%s)' % (n, args)
            if out is None: return S + call + ';' + R
            if not R: return S + '%s = %s;' % (rd(out), call)
            return S + '{ %s t_ = %s;%s %s = t_; }' % (ctype(out.size), call, R, rd(out))
        raise Unsup(m)

    def jump(self, t):
        if t in self.addrs:
            self.labels.add(t)
            # A backward jump (a loop) gets a compiler barrier: with the registers in C locals a
            # spin loop like "wait until another thread sets this byte" (0x7ed930, a job wait in
            # level 1) had no memory access but that load, the compiler read it once and the game
            # hung (2026-12-05). The barrier makes every pass read guest memory again.
            if PROMOTE and t <= self.cur_addr: return '{ FGM_LOOP_BARRIER goto L_%x; }' % t
            return 'goto L_%x;' % t
        S = self.store(self.cur_d)
        if t in self.entries: return '{ %sf_%08x(c); return; }' % (S, t)
        return '{ %sjmp_ind(c, 0x%xULL); return; }' % (S, t)

    # ---- registers held in C locals ---------------------------------------
    # Every register access used to go to c->r (memory). The compiler cannot keep those in host
    # registers: c is handed to every callee, so any guest store might change it as far as it
    # knows. Here the general registers, the flag bytes, the x87 slots and the x87 TOP field are
    # C locals inside each function: read from c->r at entry and after every call, written back
    # (only those that may have changed since) before calls, returns and jumps out.
    # A register accessed in a way a local cannot express (a 16-bit access to bytes 2-3, an
    # access spanning two registers) stays in c->r for that whole function.
    # Trace builds (FGM_TRACE: rt_trace reads c->r before every instruction) need --nopromote.
    def promote(self, f):
        self.pmap, self.slots, self.top = {}, [], 'c->top'
        if not PROMOTE: return
        # 0x10ac: the x87 last-instruction pointer Ghidra writes at every x87 instruction
        # x64 in Ghidra's register space: RAX..RDI at 0x00..0x38, R8..R15 at 0x80..0xb8 (8 bytes
        # each; 0x40..0x7f is never used). Until 2026-12-09 this was range(0, 0x80), so R8..R15
        # (MSVC's loop and callee-saved registers) were never C locals, always c->r memory.
        # MSVC x64 code has no x87, so no ST slots.
        regions = [(o, 8, 'g') for o in list(range(0, 0x40, 8)) + list(range(0x80, 0xc0, 8))] + \
                  [(o, 1, 'f') for o in range(FLAG_LO, FLAG_HI + 1)]
        acc, bad, used_top = {}, set(), False
        for addr, ln, txt, ops in f.ins:
            for m, out, a in ops:
                if m == 'COPY' and out is not None and out.sp == 'r' and out.size == 10 and a[0].sp == 'r' and \
                        (out.off, a[0].off) in ((0x1170, 0x1160), (0x1160, 0x1170)): used_top = True
                if m == 'COPY' and a and a[0].sp == 'r' and a[0].off == 0x10a2 and a[0].size == 2: used_top = True
                for v in ([out] if out is not None else []) + list(a):
                    if v.sp != 'r': continue
                    for ro, rs, kind in regions:
                        if v.off >= ro + rs or v.off + v.size <= ro: continue
                        k, ok = v.off - ro, v.off + v.size <= ro + rs and v.off >= ro
                        if ok and kind == 'g': ok = (k, v.size) in ((0, 8), (0, 4), (0, 2), (0, 1), (1, 1))
                        if ok and kind == 'x': ok = k == 0 and v.size == 10
                        if ok: acc.setdefault(ro, set()).add((v.off, v.size))
                        else: bad.add(ro)
        kinds = {ro: kind for ro, rs, kind in regions}
        for ro in sorted(acc):
            if ro in bad: continue
            kind = kinds[ro]
            self.slots.append((ro, kind))
            for off, size in acc[ro]:
                if kind == 'g':
                    self.pmap[(off, size)] = 'r_%x.%s' % (ro, {8: 'q', 4: 'd', 2: 'w', 1: 'b[%d]' % (off - ro)}[size])
                else:
                    self.pmap[(off, size)] = ('fl_%x' if kind == 'f' else 's_%x') % ro
        if used_top: self.slots.append(('top', 't')); self.top = 'top_'
        self.sbit = {s[0]: 1 << i for i, s in enumerate(self.slots)}

    def wbits(self, m, out, a):
        """slots an op writes"""
        b = 0
        if out is not None and out.sp == 'r':
            for (ro, kind) in self.slots:
                if kind == 't': continue
                rs = {'g': 8, 'f': 1, 'x': 10}[kind]
                if out.off < ro + rs and ro < out.off + out.size: b |= self.sbit[ro]
            if self.top == 'top_' and m == 'COPY' and out.size == 10 and a[0].sp == 'r' and \
                    (out.off, a[0].off) in ((0x1170, 0x1160), (0x1160, 0x1170)): b |= self.sbit['top']
        return b

    def slot_decl(self):
        d = []
        for ro, kind in self.slots:
            if kind == 'g': d.append('GReg r_%x = { .q = R8(0x%x) };' % (ro, ro))
            elif kind == 'f': d.append('uint8_t fl_%x = R1(0x%x);' % (ro, ro))
            elif kind == 'x': d.append('double s_%x = R10(0x%x);' % (ro, ro))
            else: d.append('uint32_t top_ = c->top;')
        return d

    def store(self, dirty):
        s = ''
        for ro, kind in self.slots:
            if not dirty & self.sbit[ro]: continue
            if kind == 'g': s += 'R8(0x%x) = r_%x.q; ' % (ro, ro)
            elif kind == 'f': s += 'R1(0x%x) = fl_%x; ' % (ro, ro)
            elif kind == 'x': s += 'R10(0x%x) = s_%x; ' % (ro, ro)
            else: s += 'c->top = top_; '
        return s

    def reload(self):
        s = ''
        for ro, kind in self.slots:
            if kind == 'g': s += ' r_%x.q = R8(0x%x);' % (ro, ro)
            elif kind == 'f': s += ' fl_%x = R1(0x%x);' % (ro, ro)
            elif kind == 'x': s += ' s_%x = R10(0x%x);' % (ro, ro)
            else: s += ' top_ = c->top;'
        return s

    def dirty_flow(self, f):
        """per op: slots that may differ from c->r just before it (written since entry or the last
        call); self.dop[(ii, oi)], self.dft[ii] = after the instruction (its fall-through)"""
        self.dop, self.dft = {}, {}
        if not self.slots: return
        idx = {ins[0]: i for i, ins in enumerate(f.ins)}
        n = len(f.ins)
        din = [0] * n
        allw = []
        for addr, ln, txt, ops in f.ins:
            w = 0
            for m, out, a in ops: w |= self.wbits(m, out, a)
            allw.append(w)
        def walk(ii, record):
            addr, ln, txt, ops = f.ins[ii]
            inner = any(m in ('BRANCH', 'CBRANCH') and a[0].sp == 'c' for m, out, a in ops)
            d = din[ii] | (allw[ii] if inner else 0)
            outs = []
            term = False
            for oi, (m, out, a) in enumerate(ops):
                if record: self.dop[(ii, oi)] = d
                if m in ('BRANCH', 'CBRANCH') and a[0].sp != 'c' and a[0].off in idx: outs.append((idx[a[0].off], d))
                if m == 'BRANCHIND':
                    for t in self.switches.get(addr, ()):
                        if t in idx: outs.append((idx[t], d))
                # a call syncs c->r, but inside an instruction with its own branches (CPUID's
                # per-leaf calls) a later call in op order may be reached without passing this one
                if m in ('CALL', 'CALLIND', 'CALLOTHER') and not inner: d = 0
                d |= self.wbits(m, out, a)
                term = m in ('BRANCH', 'RETURN', 'BRANCHIND') and not (m == 'BRANCH' and a[0].sp == 'c')
            if inner: d |= allw[ii]
            if record: self.dft[ii] = d
            if not term and addr + ln in idx: outs.append((idx[addr + ln], d))
            return outs
        changed = True
        while changed:
            changed = False
            for ii in range(n):
                for j, d in walk(ii, False):
                    if din[j] | d != din[j]: din[j] |= d; changed = True
        for ii in range(n): walk(ii, True)

    # ---- dead flag / dead temp removal ----------------------------------
    def dce(self, f, targets):
        # Flag liveness over the whole function (bit k = flag byte FLAG_LO + k). A flag write that
        # no path reads before it is overwritten is dropped. Assumptions: a CALL clobbers the flags
        # and the callee does not read them; RETURN and jumps out of the function keep every flag
        # (hand-written code may hand flags to its caller). Instructions with branches inside their
        # own p-code (REP, shifts by CL...) are left alone and read every flag.
        ALL = (1 << (FLAG_HI - FLAG_LO + 1)) - 1
        def bits(v):
            if v is None or v.sp != 'r' or v.off > FLAG_HI or v.off + v.size <= FLAG_LO: return 0
            b = 0
            for o in range(max(v.off, FLAG_LO), min(v.off + v.size, FLAG_HI + 1)): b |= 1 << (o - FLAG_LO)
            return b
        idx = {ins[0]: i for i, ins in enumerate(f.ins)}
        inner = [any(m in ('BRANCH', 'CBRANCH') and a[0].sp == 'c' for m, out, a in ops) for addr, ln, txt, ops in f.ins]
        live_in = [0] * len(f.ins)
        def tgt(t): return live_in[idx[t]] if t in idx else ALL
        def scan(ii, mark):
            addr, ln, txt, ops = f.ins[ii]
            if inner[ii]: return ALL
            live = tgt(addr + ln)              # fall-through (dropped below if the last op does not fall through)
            for oi in range(len(ops) - 1, -1, -1):
                m, out, a = ops[oi]
                if m == 'RETURN' or m == 'BRANCHIND': live = ALL
                elif m == 'BRANCH': live = tgt(a[0].off)
                elif m == 'CBRANCH': live |= tgt(a[0].off) | bits(a[1])
                elif m in ('CALL', 'CALLIND'):
                    live = ALL if txt.startswith('INT') else 0
                    for v in a[1:]: live |= bits(v)
                else:
                    ob = bits(out)
                    if ob and out.size == 1 and not (live & ob) and m != 'CALLOTHER':
                        if mark is not None: mark.add((ii, oi))
                        continue                 # dropped: its inputs are not read
                    live &= ~ob
                    for v in a: live |= bits(v)
            return live
        changed = True
        while changed:
            changed = False
            for ii in range(len(f.ins) - 1, -1, -1):
                v = scan(ii, None)
                if v != live_in[ii]: live_in[ii] = v; changed = True
        dead = set()
        for ii in range(len(f.ins)): scan(ii, dead)
        for ii, (addr, ln, txt, ops) in enumerate(f.ins):
            if any(m in ('BRANCH', 'CBRANCH') and a[0].sp == 'c' for m, out, a in ops):
                keep = [o for oi, o in enumerate(ops) if (ii, oi) not in dead] if False else ops
                continue
            used = set()
            new = []
            for oi in range(len(ops) - 1, -1, -1):
                m, out, a = ops[oi]
                drop = (ii, oi) in dead
                if not drop and out is not None and out.sp == 'u' and m not in CTRL and m != 'LOAD' \
                        and not any(out.off < o + s and o < out.off + out.size for o, s in used):
                    drop = True
                if drop: continue
                if out is not None and out.sp == 'u':
                    used = {(o, s) for o, s in used if not (out.off <= o and o + s <= out.off + out.size)}
                for v in a:
                    if v.sp == 'u': used.add((v.off, v.size))
                new.append(ops[oi])
            new.reverse()
            f.ins[ii][3] = new

    # ---- one function ----------------------------------------------------
    def function(self, f):
        self.addrs = {i[0] for i in f.ins}
        self.labels, self.plabels = set(), set()
        targets = set()
        for addr, ln, txt, ops in f.ins:
            for m, out, a in ops:
                if m in ('BRANCH', 'CBRANCH') and a[0].sp == 'm': targets.add(a[0].off)
            targets.update(self.switches.get(addr, ()))
        if self.flagdce: self.dce(f, targets)
        self.promote(f)
        self.dirty_flow(f)
        ALLD = (1 << len(self.slots)) - 1
        # unique temps: scalars, or byte clusters when sizes overlap
        us = set()
        for addr, ln, txt, ops in f.ins:
            for m, out, a in ops:
                for v in ([out] if out is not None else []) + a:
                    if v.sp == 'u': us.add((v.off, v.size))
        self.uscalar, self.ucluster, decl = set(), {}, []
        cl = []
        for off, size in sorted(us):
            if cl and off < cl[-1][1]:
                cl[-1][1] = max(cl[-1][1], off + size); cl[-1][2].append((off, size))
            else:
                cl.append([off, off + size, [(off, size)]])
        for base, end, mem in cl:
            if len(mem) == 1 and ctype(mem[0][1]):
                self.uscalar.add(mem[0]); decl.append('%s u%x_%d;' % (ctype(mem[0][1]), mem[0][0], mem[0][1]))
            else:
                for k in mem: self.ucluster[k] = base
                decl.append('uint8_t ub%x[%d];' % (base, max(end - base, 16)))
        body = []
        n = len(f.ins)
        for ii, (addr, ln, txt, ops) in enumerate(f.ins):
            lines, term = [], False
            self.cur_txt = txt
            self.cur_addr = addr
            for oi, o in enumerate(ops):
                self.cur_d = self.dop.get((ii, oi), ALLD)
                try:
                    s = self.op(f, addr, oi, o, addr + ln)
                    if not self.stack_insn(): s = self.order_globals(s)
                except Unsup as e:
                    self.unsup[str(e)] += 1
                    s = 'UNSUP(c, 0x%xULL); /* %s */' % (addr, e)
                except KeyError as e:
                    self.unsup['key_' + o[0]] += 1
                    s = 'UNSUP(c, 0x%xULL); /* %s %s */' % (addr, o[0], e)
                lines.append((oi, s))
                term = o[0] in ('BRANCH', 'RETURN', 'BRANCHIND') and not (o[0] == 'BRANCH' and o[2][0].sp == 'c')
            body.append((addr, txt, lines, len(ops)))
            nxt = addr + ln
            if not term and (ii + 1 >= n or f.ins[ii + 1][0] != nxt):
                self.cur_d = self.dft.get(ii, ALLD)
                body.append((None, None, [(-1, self.jump(nxt))], 0))
        out = []
        if f.entry in OVERRIDES:
            # the host may replace this function at run time (see fgm/overrides.txt)
            # f_ADDR_orig stays callable so a host override can wrap the original (logging, checks)
            out += ['void (*ov_%08x)(Cpu *c);' % f.entry, 'void f_%08x_orig(Cpu *c);' % f.entry,
                    'void f_%08x(Cpu *c) { if (ov_%08x) ov_%08x(c); else f_%08x_orig(c); }' % ((f.entry,) * 4),
                    'void f_%08x_orig(Cpu *restrict c) {' % f.entry]
        else:
            # restrict: guest memory (MB + address) never overlaps the register file in *c, so the
            # compiler may keep registers in host registers across guest stores (FGM_FN_ENTRY: cpu.h)
            out.append('void f_%08x(Cpu *restrict c) {' % f.entry)
        out.append('  FGM_FN_ENTRY')
        for i in range(0, len(decl), 8): out.append('  ' + ' '.join(decl[i:i + 8]))
        sd = self.slot_decl()
        for i in range(0, len(sd), 6): out.append('  ' + ' '.join(sd[i:i + 6]))
        # instructions are emitted in address order; the entry is not always the lowest one
        if f.ins[0][0] != f.entry:
            if f.entry not in self.addrs: raise SystemExit('entry %x has no instruction' % f.entry)
            self.labels.add(f.entry)
            out.append('  goto L_%x;' % f.entry)
        for addr, txt, lines, nops in body:
            if addr is None:
                out.append('  ' + lines[0][1]); continue
            pl = {j for a, j in self.plabels if a == addr}
            out.append(('L_%x: ;' % addr if addr in self.labels else '') + '  TR(0x%xULL); /* %s */' % (addr, txt.replace('*/', '* /')))
            for oi, s in lines:
                if oi in pl: out.append('P_%x_%d: ;' % (addr, oi))
                out.append('  ' + s)
            if nops in pl: out.append('P_%x_%d: ;' % (addr, nops))
        out.append('}')
        return '\n'.join(out)


def main():
    pdir, funcs, indirect, outdir = sys.argv[1:5]
    only, flagdce = None, True
    args = sys.argv[5:]
    while args:
        a = args.pop(0)
        if a == '--only': only = {int(x, 16) for x in args.pop(0).split(',')}
        elif a == '--noflagdce': flagdce = False
        elif a == '--nopromote':
            global PROMOTE
            PROMOTE = False
        elif a == '--reloc':
            global RELOC_SITES, RELOC_DELTA
            RELOC_SITES, RELOC_DELTA = load_relocs(args.pop(0), int(args.pop(0), 16))
            print('relocation sites: %d, delta %+#x' % (len(RELOC_SITES), RELOC_DELTA))
        elif a == '--table':          # name of the address -> function table (one per module)
            global TABLE
            TABLE = args.pop(0)
        elif a == '--overrides':
            for line in open(args.pop(0)):
                line = line.split('#')[0].strip()
                if line: OVERRIDES.add(int(line, 16))
        elif a == '--break':
            global BREAK
            BREAK = args.pop(0)
    os.makedirs(outdir, exist_ok=True)
    entries = {}
    for line in list(open(funcs))[1:]:
        p = line.rstrip('\n').split('\t')
        entries[int(p[0], 16)] = p[1]
    switches = {}
    for line in list(open(indirect))[1:]:
        p = line.rstrip('\n').split('\t')
        if p[2] == 'jmp' and len(p) > 3 and p[3]:
            # targets like EXTERNAL:000000ee are import thunks: left to jmp_ind at run time
            tg = [int(x, 16) for x in p[3].split(';') if ':' not in x]
            if tg: switches[int(p[0], 16)] = tg
    userops = {}
    for line in open(os.path.join(pdir, 'userops.tsv')):
        i, nme = line.rstrip('\n').split('\t')
        userops[int(i)] = nme
    g = Gen(entries, switches, userops, flagdce)
    done, fi, buf, nops = [], 0, [], 0

    def flush():
        nonlocal fi, buf
        if not buf: return
        with open(os.path.join(outdir, 'gen_%03d.c' % fi), 'w', newline='\n') as w:
            w.write('#define FGM_GEN 1\n#include "cpu.h"\n#include "gen.h"\n\n' +'\n\n'.join(buf) + '\n')
        fi += 1; buf = []

    for f in parse(os.path.join(pdir, 'pcode.txt'), only):
        if not f.ins: continue
        buf.append(g.function(f)); done.append(f.entry)
        nops += sum(len(i[3]) for i in f.ins)
        if len(buf) >= PER: flush()
    flush()
    with open(os.path.join(outdir, 'gen.h'), 'w', newline='\n') as w:
        proto = entries if only is None else {e: 0 for e in done}
        w.write('#pragma once\n' + ''.join('void f_%08x(Cpu *c);\n' % e for e in sorted(proto)))
    with open(os.path.join(outdir, 'gen_table.c'), 'w', newline='\n') as w:
        count = 'gen_count' if TABLE == 'gen_table' else TABLE + '_count'
        w.write('#include "cpu.h"\n#include "gen.h"\nconst FnEnt %s[] = {\n' % TABLE)
        w.write(''.join('  {0x%xULL, f_%08x},\n' % (e, e) for e in sorted(done)))
        w.write('};\nconst unsigned %s = %d;\n' % (count, len(done)))
    # gen files left from an earlier run that made more of them would be built and linked too
    for name in os.listdir(outdir):
        m = re.fullmatch(r'gen_(\d{3})\.c', name)
        if m and int(m.group(1)) >= fi:
            os.remove(os.path.join(outdir, name)); print('removed stale', name)
    print('functions=%d files=%d ops_emitted=%d' % (len(done), fi, nops))
    if RELOC_SITES: print('relocated operands: %d' % RELOC_FIXED[0])
    for k, v in g.unsup.most_common(40): print('  unsupported %-20s %d' % (k, v))


main()
