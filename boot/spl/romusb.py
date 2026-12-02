#!/usr/bin/env python3
import argparse
import ctypes
import ctypes.util
import hashlib
import os
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', '..', 'out', 'spl')
ALLOW = os.path.join(OUT, 'allow.txt')
LOG = os.path.join(OUT, 'romusb.log')

VID = 0xa108
PID = 0xeaef
LOAD = 0x80001000
ENTRY = 0x80001800
MAXSPL = 20480
HDR = 0x800
STOCK_LEN = {'r1': 0x43c0, 'v1': 0x43b4}
KINDS = ('spin', 'wdt', 'hib', 'stock', 'ours', 'repair')
BLOCK0 = ('stock', 'ours')
EP_BULK_OUT = 0x01
IFACE = 0
GET_CPU_INFO = 0
SET_DATA_ADDRESS = 1
SET_DATA_LENGTH = 2
PROGRAM_START1 = 4
TYPE_OUT = 0x40
TYPE_IN = 0xc0
CTRL_MS = 2000
BULK_MS = 5000
BULK_CHUNK = 0x8000


class RomError(Exception):
    pass


class Descriptor(ctypes.Structure):
    _fields_ = [
        ('bLength', ctypes.c_uint8),
        ('bDescriptorType', ctypes.c_uint8),
        ('bcdUSB', ctypes.c_uint16),
        ('bDeviceClass', ctypes.c_uint8),
        ('bDeviceSubClass', ctypes.c_uint8),
        ('bDeviceProtocol', ctypes.c_uint8),
        ('bMaxPacketSize0', ctypes.c_uint8),
        ('idVendor', ctypes.c_uint16),
        ('idProduct', ctypes.c_uint16),
        ('bcdDevice', ctypes.c_uint16),
        ('iManufacturer', ctypes.c_uint8),
        ('iProduct', ctypes.c_uint8),
        ('iSerialNumber', ctypes.c_uint8),
        ('bNumConfigurations', ctypes.c_uint8),
    ]


def load_libusb():
    name = ctypes.util.find_library('usb-1.0') or 'libusb-1.0.so.0'
    try:
        lib = ctypes.CDLL(name, use_errno=True)
    except OSError as e:
        raise RomError('libusb-1.0 not found (%s)' % e)
    lib.libusb_init.argtypes = [ctypes.c_void_p]
    lib.libusb_exit.argtypes = [ctypes.c_void_p]
    lib.libusb_get_device_list.restype = ctypes.c_ssize_t
    lib.libusb_get_device_list.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))]
    lib.libusb_free_device_list.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_get_device_descriptor.argtypes = [ctypes.c_void_p, ctypes.POINTER(Descriptor)]
    lib.libusb_get_bus_number.restype = ctypes.c_uint8
    lib.libusb_get_bus_number.argtypes = [ctypes.c_void_p]
    lib.libusb_get_port_numbers.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_int]
    lib.libusb_open.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    lib.libusb_close.argtypes = [ctypes.c_void_p]
    lib.libusb_kernel_driver_active.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_detach_kernel_driver.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_control_transfer.argtypes = [ctypes.c_void_p, ctypes.c_uint8, ctypes.c_uint8,
                                            ctypes.c_uint16, ctypes.c_uint16, ctypes.c_void_p,
                                            ctypes.c_uint16, ctypes.c_uint]
    lib.libusb_bulk_transfer.argtypes = [ctypes.c_void_p, ctypes.c_uint8, ctypes.c_void_p,
                                         ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.c_uint]
    lib.libusb_error_name.restype = ctypes.c_char_p
    lib.libusb_error_name.argtypes = [ctypes.c_int]
    if lib.libusb_init(None) != 0:
        raise RomError('libusb_init failed')
    return lib


def err(lib, rc):
    try:
        return lib.libusb_error_name(rc).decode('ascii', 'replace')
    except Exception:
        return str(rc)


def port_path(lib, dev):
    buf = (ctypes.c_uint8 * 7)()
    k = lib.libusb_get_port_numbers(dev, buf, 7)
    bus = lib.libusb_get_bus_number(dev)
    if k <= 0:
        return str(bus)
    return '%d-%s' % (bus, '.'.join(str(buf[i]) for i in range(k)))


def open_at(lib, want):
    lst = ctypes.POINTER(ctypes.c_void_p)()
    n = lib.libusb_get_device_list(None, ctypes.byref(lst))
    if n < 0:
        raise RomError('libusb_get_device_list %s' % err(lib, n))
    matches = []
    for i in range(n):
        dev = lst[i]
        d = Descriptor()
        if lib.libusb_get_device_descriptor(dev, ctypes.byref(d)) != 0:
            continue
        if d.idVendor == VID and d.idProduct == PID:
            matches.append((dev, port_path(lib, dev)))
    paths = [p for _, p in matches]
    if len(matches) != 1:
        lib.libusb_free_device_list(lst, 1)
        where = (' at ' + ', '.join(paths)) if paths else ''
        raise RomError('expected exactly one %04x:%04x, found %d%s' % (VID, PID, len(matches), where))
    dev, path = matches[0]
    if want is not None and path != want:
        lib.libusb_free_device_list(lst, 1)
        raise RomError('%04x:%04x is at %s, not the recorded port %s' % (VID, PID, path, want))
    h = ctypes.c_void_p()
    rc = lib.libusb_open(dev, ctypes.byref(h))
    lib.libusb_free_device_list(lst, 1)
    if rc != 0:
        raise RomError('libusb_open %s' % err(lib, rc))
    return h, path


def claim(lib, h):
    try:
        if lib.libusb_kernel_driver_active(h, IFACE) == 1:
            lib.libusb_detach_kernel_driver(h, IFACE)
    except Exception:
        pass
    rc = lib.libusb_claim_interface(h, IFACE)
    if rc != 0:
        raise RomError('claim interface %s' % err(lib, rc))


def control_in(lib, h, req, length):
    buf = (ctypes.c_uint8 * length)()
    rc = lib.libusb_control_transfer(h, TYPE_IN, req, 0, 0, buf, length, CTRL_MS)
    if rc < 0:
        raise RomError('control req %d %s' % (req, err(lib, rc)))
    return bytes(buf[:rc])


def control_out(lib, h, req, value, index):
    rc = lib.libusb_control_transfer(h, TYPE_OUT, req, value, index, None, 0, CTRL_MS)
    if rc < 0:
        raise RomError('control req %d %s' % (req, err(lib, rc)))


def bulk_out(lib, h, data):
    buf = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
    base = ctypes.addressof(buf)
    off = 0
    while off < len(data):
        chunk = min(BULK_CHUNK, len(data) - off)
        sent = ctypes.c_int(0)
        rc = lib.libusb_bulk_transfer(h, EP_BULK_OUT, ctypes.c_void_p(base + off), chunk, ctypes.byref(sent), BULK_MS)
        if rc != 0:
            raise RomError('bulk out %s' % err(lib, rc))
        if sent.value <= 0:
            raise RomError('bulk out sent 0 bytes')
        off += sent.value


def read_file(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError as e:
        raise RomError('cannot read %s (%s)' % (path, e))


def allow_lookup(md5, board):
    if not os.path.exists(ALLOW):
        raise RomError('no allow list at %s' % ALLOW)
    for line in read_file(ALLOW).decode('ascii', 'replace').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        f = line.split()
        if len(f) < 4:
            continue
        if f[0] == md5 and f[2] == board:
            if f[1] not in KINDS:
                raise RomError('allow kind %s not one of %s' % (f[1], ' '.join(KINDS)))
            return f[1], f[2], ' '.join(f[3:])
    raise RomError('image md5 %s for board %s not on the allow list' % (md5, board))


def read_unit(path):
    u = {'parts': [], 'raws': []}
    for line in read_file(path).decode('ascii', 'replace').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        key, _, val = line.partition(' ')
        val = val.strip()
        if key == 'part':
            f = val.split()
            if len(f) < 3:
                raise RomError('unit record part line not "part <name> <offset> <size> [flags]": %s' % line)
            u['parts'].append((f[0], int(f[1], 0), int(f[2], 0)))
        elif key == 'raw':
            f = val.split()
            if len(f) != 3:
                raise RomError('unit record raw line not "raw <name> <offset> <size>": %s' % line)
            u['raws'].append((f[0], int(f[1], 0), int(f[2], 0)))
        elif key in u:
            raise RomError('unit record repeats %s' % key)
        else:
            u[key] = val
    for need in ('board', 'serial'):
        if need not in u:
            raise RomError('unit record missing %s' % need)
    if u['board'] not in STOCK_LEN:
        raise RomError('unit record board %s not r1 or v1' % u['board'])
    return u


REC = 48


def repair_table_in(data, raws):
    if not raws:
        return False
    name0, off0, sz0 = raws[0]
    anchor = name0.encode('ascii').ljust(32, b'\x00') + struct.pack('<II', sz0, off0)
    start = 0
    while True:
        i = data.find(anchor, start)
        if i < 0:
            return False
        ok = True
        for j, (name, off, sz) in enumerate(raws):
            rec = data[i + j * REC:i + j * REC + REC]
            if len(rec) < 40:
                ok = False
                break
            rn = rec[:32].split(b'\x00', 1)[0].decode('ascii', 'replace')
            rsz, roff = struct.unpack('<II', rec[32:40])
            if rn != name or rsz != sz or roff != off:
                ok = False
                break
        if ok and struct.pack('<II', len(raws), LOAD + i) in data:
            return True
        start = i + 1


def prepare(image, unit_path):
    data = read_file(image)
    md5 = hashlib.md5(data).hexdigest()
    unit = read_unit(unit_path)
    kind, _board, source = allow_lookup(md5, unit['board'])
    if kind in ('stock', 'repair') and source.split(':')[:2] != [kind, unit['serial']]:
        raise RomError('allow %s source %s is not for serial %s' % (kind, source, unit['serial']))
    if kind in BLOCK0:
        n = int.from_bytes(data[0x0c:0x0e], 'little')
        if kind == 'stock' and n != STOCK_LEN[unit['board']]:
            raise RomError('stock header length %#x is not %#x' % (n, STOCK_LEN[unit['board']]))
        if n < HDR:
            raise RomError('header length %#x under the %#x header' % (n, HDR))
    else:
        n = len(data)
    if n <= 0 or n > MAXSPL:
        raise RomError('send length %d outside 1 to %d bytes' % (n, MAXSPL))
    if n > len(data):
        raise RomError('image is %d bytes, shorter than its send length %d' % (len(data), n))
    if kind == 'repair':
        if not unit['raws']:
            raise RomError('unit record has no raw table lines for the repair check')
        if not repair_table_in(data, unit['raws']):
            raise RomError('repair image does not carry the unit record raw table')
    return data, kind, unit, n, md5


def write_log(port, md5, kind, verb):
    try:
        d = os.path.dirname(LOG)
        if d:
            os.makedirs(d, exist_ok=True)
        with open(LOG, 'a') as f:
            f.write('%s %s %s %s %s %s\n' % (time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
                                             socket.gethostname(), port, md5, kind, verb))
    except OSError as e:
        raise RomError('cannot write the log %s (%s)' % (LOG, e))


def need_root():
    if hasattr(os, 'geteuid') and os.geteuid() != 0:
        raise RomError('needs root; on SePC run as: ssh localhost sudo -n python3 boot/spl/romusb.py ...')


def do_info(args):
    need_root()
    lib = load_libusb()
    h, path = open_at(lib, args.port)
    try:
        s = control_in(lib, h, GET_CPU_INFO, 8)
    finally:
        lib.libusb_close(h)
        lib.libusb_exit(None)
    text = s.decode('ascii', 'replace').strip('\x00').strip()
    write_log(path, '-', 'info', 'info')
    print('%04x:%04x at %s: %s' % (VID, PID, path, text))


def do_plan(args):
    _data, kind, unit, n, md5 = prepare(args.image, args.unit)
    print('plan %s' % args.image)
    print('  md5 %s kind %s board %s serial %s' % (md5, kind, unit['board'], unit['serial']))
    print('  set address %#010x' % LOAD)
    print('  set length %d (%#x)' % (n, n))
    print('  bulk out ep %#04x: %d bytes' % (EP_BULK_OUT, n))
    print('  program start1 %#010x once, never retried' % ENTRY)
    if args.port:
        print('  recorded port %s (not checked, no device opened)' % args.port)


def do_run(args):
    need_root()
    data, kind, unit, n, md5 = prepare(args.image, args.unit)
    lib = load_libusb()
    h, path = open_at(lib, args.port)
    claim(lib, h)
    start_rc = 0
    try:
        control_out(lib, h, SET_DATA_ADDRESS, (LOAD >> 16) & 0xffff, LOAD & 0xffff)
        control_out(lib, h, SET_DATA_LENGTH, (n >> 16) & 0xffff, n & 0xffff)
        bulk_out(lib, h, data[:n])
        write_log(path, md5, kind, 'run')
        start_rc = lib.libusb_control_transfer(h, TYPE_OUT, PROGRAM_START1,
                                               (ENTRY >> 16) & 0xffff, ENTRY & 0xffff,
                                               None, 0, CTRL_MS)
    finally:
        try:
            lib.libusb_release_interface(h, IFACE)
        except Exception:
            pass
        lib.libusb_close(h)
    tail = '' if start_rc == 0 else ' (start1 status %s, not retried)' % err(lib, start_rc)
    lib.libusb_exit(None)
    print('ran %s (%s %s) %d bytes to %#x, started %#x, port %s%s'
          % (args.image, kind, unit['board'], n, LOAD, ENTRY, path, tail))


def main():
    ap = argparse.ArgumentParser(prog='romusb.py')
    sub = ap.add_subparsers(dest='cmd', required=True)
    pi = sub.add_parser('info')
    pi.add_argument('--port')
    pr = sub.add_parser('run')
    pr.add_argument('image')
    pr.add_argument('unit')
    pr.add_argument('--port', required=True)
    pp = sub.add_parser('plan')
    pp.add_argument('image')
    pp.add_argument('unit')
    pp.add_argument('--port')
    args = ap.parse_args()
    try:
        if args.cmd == 'info':
            do_info(args)
        elif args.cmd == 'run':
            do_run(args)
        else:
            do_plan(args)
    except RomError as e:
        sys.stderr.write('romusb: %s\n' % e)
        sys.exit(1)


if __name__ == '__main__':
    main()
