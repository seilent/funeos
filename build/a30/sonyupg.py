import contextlib
import hashlib
import os
import re
import stat
import struct
import subprocess
import sys
import threading
import zlib

SERIES = ("a30", "a40", "a50", "zx300")
HEADER_AT, TABLE_AT, ROW = 16, 48, 16
LIST_ENTRY, SYSTEM_ENTRY = 1, 6
LIST_LIMIT = 1 << 20
CHUNK = 4096
PIECE = 1 << 20


def die(msg):
    raise SystemExit("sonyupg: " + msg)


def die_if(bad, msg):
    if bad:
        die(msg)


def read_keys(path, series):
    st = os.lstat(path)
    die_if(not stat.S_ISREG(st.st_mode), "%s is not a regular file" % path)
    die_if(st.st_mode & 0o022, "%s can be written by its group or by everyone" % path)
    form = r"(wrap|iv) ([!-~]{16})|(kas (?:%s)) ([0-9a-fA-F]{64})" % "|".join(SERIES)
    values = {}
    with open(path, encoding="latin-1") as f:
        for number, line in enumerate(f, 1):
            m = re.fullmatch(form, line.rstrip("\n"))
            die_if(not m, "%s line %d is no wrap, iv or kas line of the right form" % (path, number))
            name = m[1] or m[3]
            die_if(name in values, "%s line %d is a second %s line" % (path, number, name))
            values[name] = m[2] or m[4]
    for name in ("wrap", "iv", "kas " + series):
        die_if(name not in values, "%s has no %s line" % (path, name))
    return values["wrap"].encode(), values["iv"].encode(), bytes.fromhex(values["kas " + series])


def openssl(mode, key, iv):
    return ["openssl", "enc", "-d", "-aes-128-" + mode, "-nopad", "-K", key.hex()] + (["-iv", iv.hex()] if iv else [])


def decrypt(data, what, mode, key, iv=None):
    r = subprocess.run(openssl(mode, key, iv), input=data, stdout=subprocess.PIPE)
    if r.returncode != 0 or len(r.stdout) != len(data):
        die("openssl on %s: rc %d, %d of %d bytes" % (what, r.returncode, len(r.stdout), len(data)))
    return r.stdout


def read_at(upg, offset, size):
    return os.pread(upg.fileno(), size, offset)


def feed(upg, offset, size, pipe):
    with contextlib.suppress(OSError), pipe:
        upg.seek(offset)
        while size and (piece := upg.read(min(size, PIECE))):
            pipe.write(piece)
            size -= len(piece)


@contextlib.contextmanager
def decrypted_entry(upg, n, offset, size, key, iv):
    p = subprocess.Popen(openssl("cbc", key, iv), stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    feeder = threading.Thread(target=feed, args=(upg, offset, size, p.stdin))
    feeder.start()
    try:
        yield p.stdout
    except BaseException:
        p.kill()
        raise
    finally:
        p.stdout.close()
        feeder.join()
        p.wait()
    die_if(p.returncode != 0, "openssl on entry %d: rc %d" % (n, p.returncode))


def check_md5(upg, path):
    stored, h = upg.read(HEADER_AT), hashlib.md5()
    while piece := upg.read(PIECE):
        h.update(piece)
    die_if(h.digest() != stored, "%s is damaged: its MD5 is not the one at its start" % path)


def read_table(upg, path, series, key, signature):
    file_size = os.fstat(upg.fileno()).st_size
    header = decrypt(read_at(upg, HEADER_AT, TABLE_AT - HEADER_AT), "the header", "ecb", key)
    die_if(header[:16] != signature, "%s does not carry the %s's signature" % (path, series))
    count, *zeros = struct.unpack("<4I", header[16:])
    die_if(any(zeros), "the header's zero fields are not zero")
    end = TABLE_AT + ROW * count
    die_if(count <= SYSTEM_ENTRY or end > file_size, "a count of %d entries does not fit this file" % count)
    table = decrypt(read_at(upg, TABLE_AT, ROW * count), "the table", "ecb", key)
    entries = []
    for n, (offset, size, *zeros) in enumerate(struct.iter_unpack("<4I", table)):
        die_if(any(zeros), "the zero fields of entry %d are not zero" % n)
        die_if(offset != end, "entry %d starts at %d, not at %d" % (n, offset, end))
        die_if(size == 0 or size % 16, "entry %d has a size of %d, not a multiple of 16 above 0" % (n, size))
        entries.append((offset, size))
        end += size
    die_if(end != file_size, "the last entry ends at %d, the file at %d" % (end, file_size))
    return entries


def listed_system(upg, offset, size, key, iv):
    die_if(size > LIST_LIMIT, "entry %d is too large for a digest list: %d bytes" % (LIST_ENTRY, size))
    data = decrypt(read_at(upg, offset, size), "entry %d" % LIST_ENTRY, "cbc", key, iv)
    text = data.split(b"\0", 1)[0].decode("latin-1")
    found = re.findall(r"^([0-9]{1,10}) ([0-9a-f]{32}) system\.img$", text, re.M)
    die_if(len(found) != 1, "entry %d lists system.img %d times, not once" % (LIST_ENTRY, len(found)))
    return int(found[0][0]), found[0][1]


def unpacked(src, left):
    number = 0
    while True:
        head = src.read(4)
        die_if(len(head) < 4, "entry %d ends without a zero length" % SYSTEM_ENTRY)
        length = int.from_bytes(head, "little")
        left -= 4
        if length == 0:
            break
        where = "chunk %d of entry %d" % (number, SYSTEM_ENTRY)
        die_if(length > left, "%s has a length of %d with %d bytes left" % (where, length, left))
        stream = zlib.decompressobj()
        try:
            data = stream.decompress(src.read(length), CHUNK + 1)
        except zlib.error as e:
            die("%s does not unpack: %s" % (where, e))
        die_if(len(data) > CHUNK, "%s unpacks to more than %d bytes" % (where, CHUNK))
        die_if(not stream.eof or stream.unused_data, "%s is not one complete zlib stream" % where)
        yield data
        left -= length
        number += 1
    while piece := src.read(PIECE):
        die_if(piece.strip(b"\0"), "entry %d has other bytes than zero after its last chunk" % SYSTEM_ENTRY)
        left -= len(piece)
    die_if(left, "entry %d is %d bytes short" % (SYSTEM_ENTRY, left))


def write_entry(path, upg, n, entry, key, iv, want_size, want_md5):
    sha256, md5, size = hashlib.sha256(), hashlib.md5(), 0
    with open(path + ".part", "xb") as out, decrypted_entry(upg, n, *entry, key, iv) as src:
        for piece in unpacked(src, entry[1]) if n == SYSTEM_ENTRY else iter(lambda: src.read(PIECE), b""):
            out.write(piece)
            sha256.update(piece)
            md5.update(piece)
            size += len(piece)
    die_if(size != want_size, "entry %d came out with %d bytes, not %d" % (n, size, want_size))
    die_if(want_md5 and md5.hexdigest() != want_md5, "entry %d does not have the MD5 of the digest list" % n)
    os.rename(path + ".part", path)
    return "sonyupg: entry %d %d bytes sha256 %s" % (n, size, sha256.hexdigest())


def main(args):
    if len(args) < 4 or args[1] not in SERIES or not all(re.fullmatch("[0-9]{1,9}", a) for a in args[4:]):
        die("usage: sonyupg.py KEYS %s UPG OUTDIR [ENTRY...]" % "|".join(SERIES))
    keys, series, upg_path, outdir = args[:4]
    die_if(not os.path.isdir(outdir) or os.listdir(outdir), "%s is not an empty folder" % outdir)
    wrap, iv, kas = read_keys(keys, series)
    opened = decrypt(kas, "the kas value", "cbc", wrap, iv)
    key, signature = opened[:16], opened[16:]
    with open(upg_path, "rb") as upg:
        die_if(os.fstat(upg.fileno()).st_size < TABLE_AT, "%s is too short for a header" % upg_path)
        check_md5(upg, upg_path)
        entries = read_table(upg, upg_path, series, key, signature)
        wanted = sorted({int(a) for a in args[4:]}) or range(len(entries))
        die_if(wanted[-1] >= len(entries), "%s has no entry %d" % (upg_path, wanted[-1]))
        wants = {n: (entries[n][1], None) for n in wanted}
        if SYSTEM_ENTRY in wants:
            wants[SYSTEM_ENTRY] = listed_system(upg, *entries[LIST_ENTRY], key, iv)
        paths = {n: os.path.join(outdir, "%d.bin" % n) for n in wanted}
        try:
            lines = [write_entry(paths[n], upg, n, entries[n], key, iv, *wants[n]) for n in wanted]
        except BaseException:
            for path in paths.values():
                for name in (path, path + ".part"):
                    if os.path.lexists(name):
                        os.unlink(name)
            raise
    print("\n".join(lines))
    print("sonyupg: %s is whole, its signature is the %s's, %d entries" % (upg_path, series, len(entries)))


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except OSError as e:
        die(str(e))
