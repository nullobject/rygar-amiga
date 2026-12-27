#!/usr/bin/env python3
"""Rygar's Z80 program: which bytes are code, and how control flows between them.

usage: program.py romdir [--report]

Program(rom).code maps every reachable address to a disz80.Ins. Code is what is
reached from the reset and interrupt vectors, the jump tables and the
continuation addresses listed here; everything else in the ROM is data.

Two banks of the banked ROM (9 and 10) hold code too, called through F000-F7FF
after the caller has set the bank. Code there is keyed 10000 + bank * 800 +
offset, the numbering rygar_core.c uses; adr() turns a key into the address the
Z80 sees and key() the other way round.
"""
import collections, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import disz80 as D
import rygar_emu

VECTORS = [0x0000, 0x0038]
# jump tables: address -> (entries, the jp (hl) that uses it)
TABLES = {0x025a: (2, (0x0123,)), 0x09bf: (12, (0x08c4,)), 0x1ac0: (7, (0x1a8e,)), 0x1fa9: (2, (0x1f7e,)),
          0x43be: (10, (0x43d9,)), 0x4859: (13, (0x4506,)),
          0xab00: (40, (0x6aad, 0x6cd4, 0x6dff, 0x6e73))}      # object update, by type
# other jp (hl): the addresses they can go to
JUMPS = {0x780a: (0x780b, 0x781d, 0x7832, 0x783b, 0x7868),      # a coroutine: see STORES_PC
         0x8cdd: (0xa4e3, 0x8553),                             # the enemy that enters from the side
         0x8f71: (0x8553,)}                                    # always entry 13h of 9E52
# routines that take their own return address off the stack and keep it
STORES_PC = {0x788f}
# places where the main program waits for the interrupt: branch back to itself
WAITS = {0x0f6d, 0x626c, 0x6283}


class Program:
    def __init__(self, romdir_or_bytes):
        r = romdir_or_bytes
        r = rygar_emu.load_roms(r) if isinstance(r, str) else r
        self.fixed, self.banked = r['fixed'], r['banked']
        self.rom = self.fixed + bytes(0x4000) + self.banked
        self.view = [self.fixed + bytes(0x3000) + self.banked[b * 0x800:b * 0x800 + 0x800] + bytes(0x800) for b in range(16)]
        self.code, self.conts, self.cont_push = {}, set(), {}
        self.jumps = dict(JUMPS)
        for t, (n, sites) in TABLES.items():
            for s in sites: self.jumps[s] = tuple(self.word(t + 2 * i) for i in range(n))
        todo = list(VECTORS)
        for v in self.jumps.values(): todo += v
        while todo:
            self._walk(todo)
            todo = self._continuations()
        self.order = sorted(self.code)
        self._graph()

    def word(self, a): return self.rom[a] | self.rom[a + 1] << 8

    @staticmethod
    def adr(k): return k if k < 0x10000 else 0xf000 | k & 0x7ff

    def key(self, a, frm):
        """the key of address a as seen by the code at key frm"""
        if not 0xf000 <= a < 0xf800: return a
        if frm >= 0x10000: return frm & ~0x7ff | a & 0x7ff
        b = None                                  # ld a,bank * 8; ld (C97F),a; ld (F808),a; call F...
        for back in range(2, 24):
            if self.rom[frm - back] == 0x3e and self.rom[frm - back + 2:frm - back + 5] in (b'\x32\x7f\xc9', b'\x32\x08\xf8'):
                b = self.rom[frm - back + 1] >> 3 & 15; break
        assert b is not None, 'bank unknown at %04X' % frm
        return 0x10000 + b * 0x800 + (a & 0x7ff)

    def decode(self, k):
        i = D.decode(self.view[(k - 0x10000) // 0x800 if k >= 0x10000 else 0], self.adr(k))
        return i._replace(addr=k, target=None if i.target is None else self.key(i.target, k))

    def _walk(self, todo):
        while todo:
            a = todo.pop()
            while a not in self.code:
                assert self.rom[a] != 0xff and (a < 0xc000 or 0x10000 <= a), 'not code: %04X' % a
                i = self.decode(a)
                assert i.flow != 'bad', 'not code: %04X' % a
                self.code[a] = i
                if i.target is not None: todo.append(i.target)
                if i.flow in ('jump', 'ret', 'ijump'): break
                a += i.n

    def _continuations(self):
        """`ld rr,address; push rr`: a return address put on the stack by hand"""
        new = []
        for a in sorted(self.code):
            i = self.code[a]
            if i.op != 'ld' or len(i.args) != 2 or not isinstance(i.args[1], int): continue
            j = self.code.get(a + i.n)
            if not j or j.op != 'push' or j.args[0] != i.args[0]: continue
            t = self.key(i.args[1], a) if a >= 0x10000 else i.args[1]
            if not (0x38 < t < 0xc000 or t >= 0x10000) or t in (0x400, 0x200): continue   # counters, a distance
            self.cont_push[j.addr] = t
            if t not in self.code: new.append(t)
        return new

    def _graph(self):
        """succ: jumps and fall-through (calls fall through); callers: routine -> call sites"""
        self.succ, self.callers = {}, collections.defaultdict(list)
        self.entries = set(VECTORS) | set(self.cont_push.values())
        for v in self.jumps.values(): self.entries |= set(v)
        for a, i in self.code.items():
            s = []
            if i.flow in ('next', 'cond', 'call', 'ccall', 'cret', 'halt'): s.append(a + i.n)
            if i.flow in ('cond', 'jump'): s.append(i.target)
            if i.flow == 'ijump': s += self.jumps[a]
            if i.flow in ('call', 'ccall'):
                self.callers[i.target].append(a)
                self.entries.add(i.target)
            self.succ[a] = [x for x in s if x in self.code]
        self.body = {}
        for e in self.entries:
            seen, q = set(), [e]
            while q:
                x = q.pop()
                if x in seen: continue
                seen.add(x); q += self.succ[x]
            self.body[e] = seen

    def ranges(self):
        out, s, e = [], None, None
        for a in self.order:
            if a != e:
                if s is not None: out.append((s, e))
                s = a
            e = a + self.code[a].n
        return out + [(s, e)]

    def jump_targets(self):
        """all Z80 addresses mapped by jump_table (jp (hl) targets and STORES_PC continuations)"""
        return sorted({t for v in self.jumps.values() for t in v} |
                      {x.addr + x.n for x in self.code.values() if x.op == 'call' and x.target in STORES_PC})


# `ex (sp),hl` that changes a return address: site -> the new one
EX_RET = {0x2ee3: 0x2851}
# the restart routines, translated in place: rst 8 HL += 2A, 10 DE = (HL)+, 18 HL = (HL),
# 20 HL += A, 28 select the bank of HL and make HL its address in the window
RST_CODE = set(range(0x08, 0x34))
# loops that pop three pairs: pop -> the djnz that closes the loop
POP3 = {0x2226: 0x222b, 0x2235: 0x223a}


class Flow:
    """Control flow of the whole program, with what is on the stack.

    A state is (routine, stack): the stack holds what was pushed since the routine
    was called: ('W', site), ('F', site) for a register pair or AF, ('R', target) for a
    return address put there by hand. next[a] are the instructions that can follow
    a, through calls and returns; pops[a] what a pop can take: W, F, R as above or
    'ret', the return address of the routine itself."""

    def __init__(self, p):
        self.p = p
        self.st = collections.defaultdict(set)
        self.next = collections.defaultdict(set)
        self.pops = collections.defaultdict(set)
        self.odd = set()
        self.q = [(e, (e, ())) for e in VECTORS]
        self.waiting = collections.defaultdict(set)    # routine -> what to do for each caller state
        while self.q:
            a, s = self.q.pop()
            if s in self.st[a]: continue
            assert len(s[1]) < 12 and len(self.st[a]) < 400, 'stack grows at %04X' % a
            self.st[a].add(s)
            self.step(a, *s)

    def go(self, a, t, e, s):
        self.next[a].add(t)
        self.q.append((t, (e, s)))

    def up(self, a, e, then):
        """leaves routine e: calls then(call site, routine, stack) for each place it was called from"""
        if (a, then) in self.waiting[e]: return
        self.waiting[e].add((a, then))
        for c in self.p.callers.get(e, ()):
            for ce, cs in list(self.st[c]): self.leave(a, then, c, ce, cs)

    def leave(self, a, then, c, ce, cs):
        self.go(a, c + self.p.code[c].n if then is None else then, ce, cs)

    def step(self, a, e, s):
        p, i = self.p, self.p.code[a]
        if i.op == 'rst': return self.go(a, a + i.n, e, s)
        if i.flow in ('call', 'ccall'):
            self.next[a].add(i.target)
            self.q.append((i.target, (i.target, ())))
            for b, then in list(self.waiting[i.target]): self.leave(b, then, a, e, s)
            if i.flow == 'call': return
        if i.op == 'push':
            s = s + ((('R', p.cont_push[a]) if a in p.cont_push else ('F' if i.args[0] == 'af' else 'W', a)),)
        elif i.op == 'pop':
            if not s:
                self.pops[a].add('ret')
                return self.up(a, e, a + i.n)
            self.pops[a].add(s[-1])
            if s[-1][0] == ('W' if i.args[0] == 'af' else 'F'): self.odd.add((a, 'pops', s[-1]))
            if a in POP3: self.pops[a] |= set(s[-3:-1]); s = s[:-2]
            s = s[:-1]
        elif a in POP3.values():
            self.next[a].add(i.target)
            return self.go(a, a + i.n, e, s)
        elif i.op == 'ex' and i.args[0] == '(sp)':
            if a in EX_RET: s, e = (('R', EX_RET[a]),), None
            elif not s or s[-1][0] != 'W': self.odd.add((a, 'ex', s))
            else: self.pops[a].add(s[-1]); s = s[:-1] + (('W', a),)
        elif i.op == 'ld' and i.args[0] == 'sp':
            if i.args[1] == 'ix': return self.up(a, e, a + i.n)   # 59B7 had made ix = sp + 2
            s = ()
        elif i.flow in ('ret', 'cret'):
            if s and s[-1][0] == 'R': self.go(a, s[-1][1], e, s[:-1])
            elif s: self.odd.add((a, 'ret on data', s))
            elif e not in VECTORS and e is not None: self.up(a, e, None)
            if i.flow == 'ret': return
        for t in p.succ[a]: self.go(a, t, e, s)


def main():
    p = Program(sys.argv[1])
    print('%d instructions, %d bytes, %d routines' % (len(p.code), sum(i.n for i in p.code.values()), len(p.entries)))
    f = Flow(p)
    for o in sorted(f.odd, key=str): print('%04X %s %s' % (o[0], D.text(p.code[o[0]]), o[1:]))
    for a, v in sorted(f.pops.items()):
        if p.code[a].op != 'pop': continue
        if len({'R' if x == 'ret' or x[0] == 'R' else x[0] for x in v}) > 1: print('%04X mixed pop' % a, v)
        elif v & {'ret'} or any(x[0] == 'R' for x in v): print('%04X drops a return address' % a, v)
    print('never reached:', ' '.join('%04X' % a for a in p.order if a not in f.st))


if __name__ == '__main__':
    main()
