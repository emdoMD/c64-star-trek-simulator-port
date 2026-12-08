#!/usr/bin/env python3
"""Recursive-descent 6502 disassembler: builds a code map from seeds."""
import sys
sys.path.insert(0, __import__('os').path.dirname(__file__))
from dis6502 import OP, ILL, operand, iocmt

def decode(data, off):
    """Return (size, text) or None."""
    op = data[off]
    entry = OP.get(op) or ILL.get(op)
    if entry is None:
        return None
    mn, mode = entry
    if mode in ('imp','acc'): n = 1
    elif mode in ('imm','zp','zpx','zpy','rel','indx','indya'): n = 2
    else: n = 3
    if off + n > len(data):
        return None
    if n == 1:
        return n, mn
    b = data[off+1:off+n]
    txt, _ = operand(mode, b, off)
    return n, mn + (' ' + txt if txt else '')

def tofile(addr):
    """Convert $8000-$BFFF address to file offset, else None."""
    if 0x8000 <= addr < 0xC000:
        return addr - 0x8000
    return None

def main(fn, seeds):
    data = open(fn,'rb').read()
    code = bytearray(len(data))
    work = list(seeds)
    calls = {}   # target -> count of refs
    branches = set()
    while work:
        pc = work.pop()
        if not (0 <= pc < len(data)) or code[pc]:
            continue
        while True:
            if not (0 <= pc < len(data)) or code[pc]:
                break
            d = decode(data, pc)
            if d is None:
                break
            n, txt = d
            code[pc:pc+n] = b'\x01' * n
            op = data[pc]
            # follow control flow
            if op in (0x4C, 0x6C):  # JMP
                tgt = data[pc+1] | data[pc+2] << 8
                f = tofile(tgt)
                if f is not None:
                    work.append(f)
                    if op == 0x4C: calls[tgt] = calls.get(tgt, 0) + 1
            elif op == 0x20:  # JSR
                tgt = data[pc+1] | data[pc+2] << 8
                f = tofile(tgt)
                if f is not None:
                    work.append(f)
                    calls[tgt] = calls.get(tgt, 0) + 1
            elif op in (0x10,0x30,0x50,0x70,0x90,0xB0,0xD0,0xF0):  # branches
                tgt = pc + 2 + (data[pc+1] if data[pc+1] < 128 else data[pc+1]-256)
                work.append(tgt)
                branches.add(tgt)
            pc += n
    # print code map: ranges
    ranges = []
    i = 0
    while i < len(data):
        if code[i]:
            j = i
            while j < len(data) and code[j]:
                j += 1
            ranges.append((i, j))
            i = j
        else:
            i += 1
    print("== CODE RANGES (file offsets; add $8000 for addresses) ==")
    for a, b in ranges:
        print('$%04X-$%04X (%d bytes)' % (a, b, b-a))
    print("\n== JSR/JMP targets ==")
    for t, c in sorted(calls.items()):
        print('$%04X x%d' % (t, c))
    print("\n== branch targets not in code map (suspicious) ==")
    for t in sorted(branches):
        if not code[t]:
            print('$%04X' % (t + 0x8000))

if __name__ == '__main__':
    fn = sys.argv[1]
    seeds = [int(s, 0) for s in sys.argv[2:]] or [0x0000, 0x0497, 0x07F3]
    main(fn, seeds)