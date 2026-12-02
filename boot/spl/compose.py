#!/usr/bin/env python3
import hashlib
import os
import sys

MAGIC = bytes([0x06, 0x05, 0x04, 0x03, 0x02, 0x55, 0xaa, 0x55])
MAXSPL = 20480
HDR = 0x800
TBL_OFF = 0x5800
TBL_END = 0x5958
EB = 0x20000
DDR_OFF = 0x4060
DDR_ID = b'M54D5121632A'
SOCID = '0x0a00'
REPAIR_MARK = b'funeos.spl=repair'

CRC7 = [
    0x00, 0x09, 0x12, 0x1b, 0x24, 0x2d, 0x36, 0x3f,
    0x48, 0x41, 0x5a, 0x53, 0x6c, 0x65, 0x7e, 0x77,
    0x19, 0x10, 0x0b, 0x02, 0x3d, 0x34, 0x2f, 0x26,
    0x51, 0x58, 0x43, 0x4a, 0x75, 0x7c, 0x67, 0x6e,
    0x32, 0x3b, 0x20, 0x29, 0x16, 0x1f, 0x04, 0x0d,
    0x7a, 0x73, 0x68, 0x61, 0x5e, 0x57, 0x4c, 0x45,
    0x2b, 0x22, 0x39, 0x30, 0x0f, 0x06, 0x1d, 0x14,
    0x63, 0x6a, 0x71, 0x78, 0x47, 0x4e, 0x55, 0x5c,
    0x64, 0x6d, 0x76, 0x7f, 0x40, 0x49, 0x52, 0x5b,
    0x2c, 0x25, 0x3e, 0x37, 0x08, 0x01, 0x1a, 0x13,
    0x7d, 0x74, 0x6f, 0x66, 0x59, 0x50, 0x4b, 0x42,
    0x35, 0x3c, 0x27, 0x2e, 0x11, 0x18, 0x03, 0x0a,
    0x56, 0x5f, 0x44, 0x4d, 0x72, 0x7b, 0x60, 0x69,
    0x1e, 0x17, 0x0c, 0x05, 0x3a, 0x33, 0x28, 0x21,
    0x4f, 0x46, 0x5d, 0x54, 0x6b, 0x62, 0x79, 0x70,
    0x07, 0x0e, 0x15, 0x1c, 0x23, 0x2a, 0x31, 0x38,
    0x41, 0x48, 0x53, 0x5a, 0x65, 0x6c, 0x77, 0x7e,
    0x09, 0x00, 0x1b, 0x12, 0x2d, 0x24, 0x3f, 0x36,
    0x58, 0x51, 0x4a, 0x43, 0x7c, 0x75, 0x6e, 0x67,
    0x10, 0x19, 0x02, 0x0b, 0x34, 0x3d, 0x26, 0x2f,
    0x73, 0x7a, 0x61, 0x68, 0x57, 0x5e, 0x45, 0x4c,
    0x3b, 0x32, 0x29, 0x20, 0x1f, 0x16, 0x0d, 0x04,
    0x6a, 0x63, 0x78, 0x71, 0x4e, 0x47, 0x5c, 0x55,
    0x22, 0x2b, 0x30, 0x39, 0x06, 0x0f, 0x14, 0x1d,
    0x25, 0x2c, 0x37, 0x3e, 0x01, 0x08, 0x13, 0x1a,
    0x6d, 0x64, 0x7f, 0x76, 0x49, 0x40, 0x5b, 0x52,
    0x3c, 0x35, 0x2e, 0x27, 0x18, 0x11, 0x0a, 0x03,
    0x74, 0x7d, 0x66, 0x6f, 0x50, 0x59, 0x42, 0x4b,
    0x17, 0x1e, 0x05, 0x0c, 0x33, 0x3a, 0x21, 0x28,
    0x5f, 0x56, 0x4d, 0x44, 0x7b, 0x72, 0x69, 0x60,
    0x0e, 0x07, 0x1c, 0x15, 0x2a, 0x23, 0x38, 0x31,
    0x46, 0x4f, 0x54, 0x5d, 0x62, 0x6b, 0x70, 0x79,
]


class ComposeError(Exception):
    pass


def crc7(data):
    c = 0
    for b in data:
        c = CRC7[((c << 1) ^ b) & 0xff]
    return c


def u16le(b):
    return b[0] | (b[1] << 8)


def u32le(b):
    return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24)


def read_file(path):
    with open(path, 'rb') as f:
        return f.read()


def read_unit(path):
    u = {'parts': [], 'raws': []}
    for line in read_file(path).decode('ascii', 'replace').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        key, _, val = line.partition(' ')
        val = val.strip()
        if key == 'part':
            u['parts'].append(val.split())
        elif key == 'raw':
            u['raws'].append(val.split())
        elif key in u:
            fail('unit record repeats %s' % key)
        else:
            u[key] = val
    return u


def fail(msg):
    sys.stderr.write('compose.py: %s\n' % msg)
    sys.exit(1)


def main():
    if len(sys.argv) != 6:
        sys.stderr.write('usage: compose.py <board> <spl.bin> <dump> <unit record> <out>\n')
        sys.exit(2)
    board, splp, dumpp, unitp, outp = sys.argv[1:6]
    try:
        spl = read_file(splp)
        sdir = os.path.dirname(os.path.realpath(splp))
        smd5 = read_file(os.path.join(sdir, 'spl.md5')).decode('ascii', 'replace').strip()
        dump = read_file(dumpp)
        unit = read_unit(unitp)
    except OSError as e:
        fail(str(e))

    if board not in ('r1', 'v1'):
        fail('board %s is not r1 or v1' % board)
    if unit.get('board') != board:
        fail('unit record board %s does not match %s' % (unit.get('board'), board))
    if unit.get('socid') != SOCID:
        fail('unit record socid %s is not %s' % (unit.get('socid'), SOCID))
    dmd5 = hashlib.md5(dump).hexdigest()
    if unit.get('dump') != dmd5:
        fail('dump md5 %s is not the unit record pin %s' % (dmd5, unit.get('dump')))
    if len(dump) < TBL_END:
        fail('dump is %d bytes, under 0x5958' % len(dump))

    if os.path.basename(sdir) != board or hashlib.md5(spl).hexdigest() != smd5:
        fail('spl %s is not the %s build (out/spl/%s/spl.bin with its spl.md5)' % (splp, board, board))
    if len(spl) < HDR:
        fail('spl is %d bytes, under the 0x800 header' % len(spl))
    length = len(spl)
    if length > MAXSPL:
        fail('spl is %d bytes, over %d' % (length, MAXSPL))
    if REPAIR_MARK in spl:
        fail('spl carries the repair marker')

    if dump[0:8] != MAGIC:
        fail('dump has no boot magic')
    if dump[0x100:0x104] != b'INGE':
        fail('dump has no INGE params at 0x100')
    if dump[0x80:0x84] != bytes([0x0a, 0x00, 0x0a, 0x00]):
        fail('dump 0x80 word is not 0a 00 0a 00')
    if dump[DDR_OFF:DDR_OFF + len(DDR_ID)] != DDR_ID:
        fail('dump DDR set at 0x4060 is not %s' % DDR_ID.decode())
    if dump[TBL_OFF:TBL_OFF + 4] != b'nand':
        fail('dump table head at 0x5800 is not nand')
    if u32le(dump[TBL_OFF + 4:TBL_OFF + 8]) != 7:
        fail('dump table count is not 7')
    dlen = u16le(dump[0x0c:0x0e])
    if dlen < HDR or dlen > TBL_OFF:
        fail('dump spl length %#x outside 0x800 to 0x5800' % dlen)
    if any(x != 0xff for x in dump[dlen:TBL_OFF]):
        fail('dump is not 0xff from its spl length to 0x5800')
    if any(x != 0xff for x in dump[TBL_END:EB]):
        fail('dump is not 0xff from 0x5958 to the end of block 0')

    out = bytearray(TBL_END)
    out[0x00:0x10] = spl[0x00:0x10]
    out[0x10:0x100] = dump[0x10:0x100]
    out[0x100:0x200] = spl[0x100:0x200]
    out[0x200:0x800] = dump[0x200:0x800]
    out[0x800:length] = spl[0x800:length]
    for i in range(length, TBL_OFF):
        out[i] = 0xff
    out[TBL_OFF:TBL_END] = dump[TBL_OFF:TBL_END]

    if bytes(out[0:8]) != MAGIC:
        fail('composed magic is wrong')
    if out[0x0a] != dump[0x0a] or out[0x0b] != dump[0x0b]:
        fail('composed ppb or bpp does not match the dump')
    if u16le(out[0x0c:0x0e]) != length:
        fail('composed length %#x is not the spl size %#x' % (u16le(out[0x0c:0x0e]), length))
    if out[0x09] != crc7(out[0x800:length]):
        fail('composed body crc7 does not match')
    if out[0x0e] != crc7(out[0x100:0x200]):
        fail('composed env crc7 does not match')
    if out[0x0f] != crc7(out[0x00:0x0f]):
        fail('composed head crc7 does not match')

    inge_len = u32le(out[0x104:0x108])
    if inge_len % 512 != 0:
        fail('INGE params length %#x is not 512 aligned' % inge_len)
    if inge_len < length:
        fail('INGE params length %#x is under the spl length %#x' % (inge_len, length))
    pd = bytearray(dump[0x100:0x200])
    po = bytearray(out[0x100:0x200])
    pd[4:8] = b'\x00\x00\x00\x00'
    po[4:8] = b'\x00\x00\x00\x00'
    if pd != po:
        fail('INGE params differ from the dump beyond the length field')

    try:
        with open(outp, 'wb') as f:
            f.write(out)
    except OSError as e:
        fail(str(e))
    sys.stdout.write('composed %s %d bytes, board %s, spl %#x, body %#x env %#x head %#x, table from the dump\n'
                     % (outp, len(out), board, length, out[0x09], out[0x0e], out[0x0f]))


if __name__ == '__main__':
    main()
