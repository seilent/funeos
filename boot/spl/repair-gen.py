#!/usr/bin/env python3
import difflib
import hashlib
import re
import sys

CHIP = 0x8000000
MASTER = 0x7d00000
TBL_OFF = 0x5800
TBL_END = 0x5958
REC = 48
MAGIC = b'nand'


def fail(msg):
    sys.stderr.write('repair-gen.py: %s\n' % msg)
    sys.exit(1)


def read_file(path, mode='r'):
    try:
        with open(path, mode) as f:
            return f.read()
    except OSError as e:
        fail(str(e))


def read_rec(path):
    board = serial = dump = None
    raw = []
    part = []
    seen = set()
    for line in read_file(path).splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        k, _, v = line.partition(' ')
        v = v.strip()
        if k not in ('raw', 'part'):
            if k in seen:
                fail('unit record repeats %s' % k)
            seen.add(k)
        if k == 'raw':
            f = v.split()
            raw.append((f[0], int(f[1], 0), int(f[2], 0)))
        elif k == 'part':
            f = v.split()
            part.append((f[0], int(f[1], 0), int(f[2], 0)))
        elif k == 'board':
            board = v
        elif k == 'serial':
            serial = v
        elif k == 'dump':
            dump = v
    return board, serial, dump, raw, part


def u32(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)


def dump_table(data):
    if data[TBL_OFF:TBL_OFF + 4] != MAGIC:
        fail('dump table head is not nand')
    count = u32(data, TBL_OFF + 4)
    if count < 1 or 8 + count * REC > TBL_END - TBL_OFF:
        fail('dump table count %d out of range' % count)
    recs = []
    for i in range(count):
        o = TBL_OFF + 8 + i * REC
        name = data[o:o + 32].split(b'\x00', 1)[0].decode('ascii', 'replace')
        if not re.fullmatch(r'[A-Za-z0-9_]+', name):
            fail('dump record %d name %r is not [A-Za-z0-9_]' % (i, name))
        recs.append((name, u32(data, o + 32), u32(data, o + 36), u32(data, o + 40), u32(data, o + 44)))
    return recs


def msize(n):
    if n % (1024 * 1024) == 0:
        return '%dm' % (n // (1024 * 1024))
    if n % 1024 == 0:
        return '%dk' % (n // 1024)
    fail('partition size %#x is not a k or m multiple' % n)


def replace_once(text, old, new, what):
    if text.count(old) != 1:
        fail('expected exactly one %s to replace, found %d' % (what, text.count(old)))
    return text.replace(old, new)


GETPART_OLD = '''	struct jz_sfcnand_burner_param *burn_param;
	static struct jz_sfcnand_partition_param partitions;

	/*read param*/
	sfc_nand_load(CONFIG_SPIFLASH_PART_OFFSET, SPINAND_PARAM_SIZE, CONFIG_SYS_TEXT_BASE);
	burn_param = (void *)(CONFIG_SYS_TEXT_BASE);
	partitions.num_partition = burn_param->partition_num;
	partitions.partition = (struct jz_sfcnand_partition *)&burn_param->partition;

	return &partitions;'''

OTA_OLD = '''	img_addr = get_part_offset_by_name(partitions, CONFIG_SPL_OTA_NAME);
	if (img_addr != -1) {
		char buf[128];
		const char *kernel2 = "ota:"CONFIG_SPL_OS_NAME2;
		sfc_nand_load(img_addr, sizeof(buf), (unsigned int)buf);
		if (!strncmp(kernel2, buf, strlen(kernel2))) {
			is_kernel2 = 1;
			kernel_name=CONFIG_SPL_OS_NAME2;
		}
	}
'''

ADC_OLD = '''#ifdef CONFIG_FUNEOS_ADC_KEY_LO
	if (spl_adc_key_kernel2()) {
		is_kernel2 = 1;
		kernel_name = CONFIG_SPL_OS_NAME2;
	}
#endif

'''

CMDLINE_OLD = '''#undef CONFIG_CLK_IGNORE_UNUSED
#define CONFIG_CLK_IGNORE_UNUSED ""'''


def main():
    if len(sys.argv) != 6:
        sys.stderr.write('usage: repair-gen.py <tree> <unit record> <dump> <board> <patch out>\n')
        sys.exit(2)
    tree, recp, dumpp, board, patchout = sys.argv[1:6]
    if board not in ('r1', 'v1'):
        fail('board %s is not r1 or v1' % board)
    rboard, serial, dpin, raw, part = read_rec(recp)
    if rboard != board:
        fail('unit record board %s does not match %s' % (rboard, board))
    if not raw or len(raw) != len(part):
        fail('unit record raw/part lines missing or unequal')
    data = read_file(dumpp, 'rb')
    if hashlib.md5(data).hexdigest() != dpin:
        fail('dump md5 does not match the unit record pin')
    recs = dump_table(data)
    if len(recs) != len(raw):
        fail('dump table has %d records, the record raw has %d' % (len(recs), len(raw)))

    off = 0
    for i, (name, size, offset, mask, mgr) in enumerate(recs):
        if (name, offset, size) != raw[i]:
            fail('dump record %d (%s %#x %#x) does not equal the raw line %r' % (i, name, offset, size, raw[i]))
        if offset != off:
            fail('dump table is not contiguous at record %d' % i)
        off += size
        pn, po, ps = part[i]
        if pn != name or po != offset:
            fail('part line %d does not match the raw name or offset' % i)
        want = size if offset + size <= MASTER else MASTER - offset
        if ps != want:
            fail('part line %d size %#x is not the master truncation %#x of the raw' % (i, ps, want))
    if off != CHIP:
        fail('dump table is not contiguous to %#x (ends at %#x)' % (CHIP, off))

    inits = []
    for name, size, offset, mask, mgr in recs:
        inits.append('\t\t{ "%s", %#xu, %#xu, %#xu, %#xu },' % (name, size, offset, mask, mgr))
    getpart_new = ('\tstatic struct jz_sfcnand_partition repair_parts[] = {\n%s\n\t};\n'
                   '\tstatic struct jz_sfcnand_partition_param partitions = '
                   '{ .num_partition = %d, .partition = repair_parts };\n\n'
                   '\treturn &partitions;') % ('\n'.join(inits), len(recs))
    mtdparts = 'mtdparts=sfc_nand:' + ','.join('%s(%s)' % (msize(s), n) for n, s, o, mk, mg in recs)
    cmdline_new = ('#undef CONFIG_CLK_IGNORE_UNUSED\n#define CONFIG_CLK_IGNORE_UNUSED " %s funeos.spl=repair "'
                   % mtdparts)

    sf = tree + '/common/spl/spl_sfc_nand_v2.c'
    cf = tree + '/include/configs/funeos_x1600.h'
    sorig = read_file(sf)
    corig = read_file(cf)
    snew = replace_once(sorig, GETPART_OLD, getpart_new, 'get_partitions body')
    snew = replace_once(snew, OTA_OLD, '', 'OTA kernel2 select')
    snew = replace_once(snew, ADC_OLD, '', 'ADC key kernel2 select')
    cnew = replace_once(corig, CMDLINE_OLD, cmdline_new, 'cmdline define')

    with open(sf, 'w') as f:
        f.write(snew)
    with open(cf, 'w') as f:
        f.write(cnew)

    diff = []
    for name, a, b in (('common/spl/spl_sfc_nand_v2.c', sorig, snew), ('include/configs/funeos_x1600.h', corig, cnew)):
        diff += list(difflib.unified_diff(a.splitlines(True), b.splitlines(True), 'a/' + name, 'b/' + name))
    with open(patchout, 'w') as f:
        f.writelines(diff)
    sys.stdout.write('repair-gen.py: %s %d partitions, %s\n' % (board, len(recs), mtdparts))


if __name__ == '__main__':
    main()
