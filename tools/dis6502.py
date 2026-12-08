#!/usr/bin/env python3
"""Minimal 6502 disassembler for a flat ROM image.

Usage: dis6502.py rom.bin [--start OFFSET] [--end OFFSET]
Emits: OFFSET: BB BB BB  MNEMONIC operand        ; comment (I/O regs)
"""
import sys

# opcodes: (mnemonic, mode)  mode: imp,zp,zpx,zpy,abs,absx,absy,ind,indx,indya,rel,acc
OP = {
0x00:('BRK','imp'),0x01:('ORA','indx'),0x06:('ASL','zp'),0x08:('PHP','imp'),
0x09:('ORA','imm'),0x0A:('ASL','acc'),0x0D:('ASL','abs'),0x0E:('ASL','abs'),0x10:('BPL','rel'),
0x11:('ORA','indya'),0x15:('ORA','zpx'),0x16:('ASL','zpx'),0x18:('CLC','imp'),
0x19:('ORA','absy'),0x1D:('ORA','absx'),0x1E:('ASL','absx'),0x20:('JSR','abs'),
0x21:('AND','indx'),0x24:('BIT','zp'),0x26:('ROL','zp'),0x28:('PLP','imp'),
0x29:('AND','imm'),0x2A:('ROL','acc'),0x2C:('BIT','abs'),0x2E:('ROL','abs'),
0x30:('BMI','rel'),0x31:('AND','indya'),0x35:('AND','zpx'),0x36:('ROL','zpx'),
0x38:('SEC','imp'),0x39:('AND','absy'),0x3D:('AND','absx'),0x3E:('ROL','absx'),
0x40:('RTI','imp'),0x41:('EOR','indx'),0x45:('EOR','zp'),0x46:('LSR','zp'),
0x48:('PHA','imp'),0x49:('EOR','imm'),0x4A:('LSR','acc'),0x4C:('JMP','abs'),
0x4E:('LSR','abs'),0x50:('BVC','rel'),0x51:('EOR','indya'),0x55:('EOR','zpx'),
0x56:('LSR','zpx'),0x58:('CLI','imp'),0x59:('EOR','absy'),0x5D:('EOR','absx'),
0x5E:('LSR','absx'),0x60:('RTS','imp'),0x61:('ADC','indx'),0x64:('STZ','zp'),
0x65:('ADC','zp'),0x66:('ROR','zp'),0x68:('PLA','imp'),0x69:('ADC','imm'),
0x6A:('ROR','acc'),0x6C:('JMP','ind'),0x6E:('ROR','abs'),0x70:('BVS','rel'),
0x71:('ADC','indya'),0x74:('STZ','zpx'),0x75:('ADC','zpx'),0x76:('ROR','zpx'),
0x78:('SEI','imp'),0x79:('ADC','absy'),0x7D:('ADC','absx'),0x7E:('ROR','absx'),
0x81:('STA','indx'),0x84:('STY','zp'),0x85:('STA','zp'),0x86:('STX','zp'),
0x88:('DEY','imp'),0x8A:('TXA','imp'),0x8C:('STY','abs'),0x8D:('STA','abs'),
0x8E:('STX','abs'),0x90:('BCC','rel'),0x91:('STA','indya'),0x94:('STY','zpx'),
0x95:('STA','zpx'),0x96:('STX','zpy'),0x98:('TYA','imp'),0x99:('STA','absy'),
0x9A:('TXS','imp'),0x9D:('STA','absx'),0xA0:('LDY','imm'),0xA1:('LDA','indx'),
0xA2:('LDX','imm'),0xA4:('LDY','zp'),0xA5:('LDA','zp'),0xA6:('LDX','zp'),
0xA8:('TAY','imp'),0xA9:('LDA','imm'),0xAA:('TAX','imp'),0xAC:('LDY','abs'),
0xAD:('LDA','abs'),0xAE:('LDX','abs'),0xB0:('BCS','rel'),0xB1:('LDA','indya'),
0xB4:('LDY','zpx'),0xB5:('LDA','zpx'),0xB6:('LDX','zpy'),0xB8:('CLV','imp'),
0xB9:('LDA','absy'),0xBA:('TSX','imp'),0xBC:('LDY','absx'),0xBD:('LDA','absx'),
0xBE:('LDX','absy'),0xC0:('CPY','imm'),0xC1:('CMP','indx'),0xC4:('CPY','zp'),
0xC5:('CMP','zp'),0xC6:('DEC','zp'),0xC8:('INY','imp'),0xC9:('CMP','imm'),
0xCA:('DEX','imp'),0xCC:('CPY','abs'),0xCD:('CMP','abs'),0xCE:('DEC','abs'),
0xD0:('BNE','rel'),0xD1:('CMP','indya'),0xD5:('CMP','zpx'),0xD6:('DEC','zpx'),
0xD8:('CLD','imp'),0xD9:('CMP','absy'),0xDD:('CMP','absx'),0xDE:('DEC','absx'),
0xE0:('CPX','imm'),0xE1:('SBC','indx'),0xE4:('CPX','zp'),0xE5:('SBC','zp'),
0xE6:('INC','zp'),0xE8:('INX','imp'),0xE9:('SBC','imm'),0xEA:('NOP','imp'),
0xEC:('CPX','abs'),0xED:('SBC','abs'),0xEE:('INC','abs'),0xF0:('BEQ','rel'),
0xF1:('SBC','indya'),0xF5:('SBC','zpx'),0xF6:('INC','zpx'),0xF8:('SED','imp'),
0xF9:('SBC','absy'),0xFD:('SBC','absx'),0xFE:('INC','absx'),
}

# common illegal opcodes worth decoding (mnemonic, mode, note)
ILL = {
0x04:('DPY','zp'),0x0C:('TOP','abs'),0x14:('DPX','zpx'),0x1A:('INC','imp'),
0x1C:('TRB','abs'),0x24:('BIT','zp'),0x2C:('BIT','abs'),0x34:('DPX','zpx'),
0x3C:('TRB','absx'),0x3A:('DEC','imp'),0x44:('DPX','zp'),0x4C:('JMP','abs'),
0x54:('DPX','zpx'),0x5A:('DEC','imp'),0x5C:('TRB','absx'),0x64:('STZ','zp'),
0x74:('STZ','zpx'),0x72:('LDA','indx'),0x73:('ORA','indya'),0x7A:('TXA','imp'),
0x7C:('TRB','absx'),0x7A:('TXA','imp'),0x7B:('SEX','imp'),0x7C:('TRB','absx'),
0x7D:('ADC','absx'),0x7E:('SBC','absx'),0x82:('NOP','imm'),0x89:('ATX','imm'),
0x8B:('XAS','imm'),0x8F:('SHA','abs'),0x92:('SHY','indya'),0x93:('SHX','indya'),
0x9C:('SHS','abs'),0x9E:('SHX','absy'),0x9F:('SHA','absy'),0xA3:('LAX','indx'),
0xA7:('LAX','zp'),0xAB:('LAX','imm'),0xAF:('LAX','abs'),0xB3:('LAX','indya'),
0xB7:('LAX','zpy'),0xBB:('LAX','absy'),0xBF:('LAX','absy'),0xC3:('DCP','indx'),
0xC7:('DCP','zp'),0xCF:('DCP','abs'),0xD3:('DCP','indya'),0xD7:('DCP','zpx'),
0xDB:('DCP','absx'),0xDF:('DCP','absy'),0xE3:('ISB','indx'),0xE7:('ISB','zp'),
0xEB:('SBC','imm'),0xEF:('ISB','abs'),0xF3:('ISB','indya'),0xF7:('ISB','zpx'),
0xFB:('ISB','absx'),0xFF:('ISB','absy'),0x02:('NOP','imp'),0x12:('NOP','imp'),
0x22:('NOP','imp'),0x32:('NOP','imp'),0x42:('NOP','imp'),0x52:('NOP','imp'),
0x62:('NOP','imp'),0x72:('LDA','indx'),0x80:('NOP','imm'),0x82:('NOP','imm'),
0x89:('ATX','imm'),0x8A:('TXA','imp'),0x8B:('XAS','imm'),0xCB:('AXS','imm'),
0xDA:('NOP','imp'),0xFA:('NXS','imp'),
}

def operand(mode, b, base):
    if mode == 'imp': return '', b
    if mode == 'acc': return 'A', b
    if mode == 'imm': return '#$%02X' % b[0], b
    if mode == 'rel': return '->$%04X' % ((base + 2 + (b[0] if b[0] < 128 else b[0]-256)) & 0xFFFF), b
    if mode == 'zp':  return '$%02X' % b[0], b
    if mode == 'zpx': return '$%02X,X' % b[0], b
    if mode == 'zpy': return '$%02X,Y' % b[0], b
    if mode == 'abs': return '$%04X' % (b[0] | b[1]<<8), b
    if mode == 'absx':return '$%04X,X' % (b[0] | b[1]<<8), b
    if mode == 'absy':return '$%04X,Y' % (b[0] | b[1]<<8), b
    if mode == 'ind': return '($%04X)' % (b[0] | b[1]<<8), b
    if mode == 'indx':return '($%02X,X)' % b[0], b
    if mode == 'indya':return '($%02X),Y' % b[0], b
    return '???', b

IO = {
    range(0xD000,0xD100): 'VIC-II', range(0xD400,0xD500): 'SID',
    range(0xDC00,0xDC10): 'CIA2', range(0xDD00,0xDD10): 'CIA1',
    0x00:'VIA?', 0x01:'CPU port (LORAM)', 0x02:'ROM select',
    0xD01F:'light pen', 0xD41F:'random noise',
}
def iocmt(addr):
    for rng, name in IO.items():
        if isinstance(rng, range) and addr in rng: return name
        if addr == rng: return name
    return None

def disasm(data, start, end):
    pc = start
    out = []
    while pc < end:
        off = pc
        op = data[off]; b = data[off+1:off+3]
        entry = OP.get(op) or ILL.get(op)
        if entry is None:
            out.append('%04X: %02X       .byte $%02X' % (off, op, op)); pc += 1; continue
        mn, mode = entry
        if mode in ('imp','acc'): n = 1
        elif mode in ('imm','zp','zpx','zpy','rel','indx','indya'): n = 2
        else: n = 3
        if off + n > len(data):
            out.append('%04X: %s' % (off, ' '.join('%02X' % x for x in data[off:])))
            break
        txt, _ = operand(mode, data[off+1:off+n], off) if n > 1 else operand(mode, b, off)
        body = ' '.join('%02X' % x for x in data[off:off+n])
        c = iocmt(off)
        # annotate absolute/zp operands that hit I/O
        if mode in ('abs','absx','absy','zp') and n > 1:
            ops = data[off+1:off+n]
            addr = ops[0] | (ops[1] << 8) if len(ops) > 1 else ops[0]
            io = iocmt(addr)
            if io: c = (c + ' ' if c else '') + 'w:' + io
        out.append('%04X: %-12s %-8s %s%s' % (off, body, mn + (' ' + txt if txt else ''), '', ('; ' + c) if c else ''))
        pc += n
    return out

def strings(data, start, end):
    res = []
    i = start
    while i < end:
        if 32 <= data[i] < 127:
            j = i
            s = ''
            while j < end and (32 <= data[j] < 127 or data[j] in (13,)):
                s += chr(data[j]); j += 1
            if len(s.strip()) >= 4:
                res.append((i, s))
                i = j; continue
        i += 1
    return res

if __name__ == '__main__':
    fn = sys.argv[1]
    data = open(fn,'rb').read()
    start, end = 0, len(data)
    args = sys.argv[2:]
    if '--start' in args: start = int(args[args.index('--start')+1], 0)
    if '--end' in args: end = int(args[args.index('--end')+1], 0)
    if '--strings' in args:
        for off, s in strings(data, start, end):
            print('%04X: %r' % (off, s))
    else:
        print('\n'.join(disasm(data, start, end)))