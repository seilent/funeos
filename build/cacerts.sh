#!/usr/bin/env bash
set -euo pipefail

cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
ca_name=cacert-2026-10-20.pem
ca_url=https://curl.se/ca/${ca_name}
ca_sha=796f1389bfea13c0ed78f663b765baaff54a508e5483786bd6ece73c5e3e3cbe

usage() {
    echo "usage: cacerts.sh OUT_DIR | cacerts.sh --pem FILE OUT_DIR" >&2
    exit 2
}

if [[ ${1:-} == --pem ]]; then
    (($# == 3)) || usage
    pem=$2 out=$3
else
    (($# == 1)) || usage
    out=$1 pem=$cache/$ca_name
    mkdir -p "$cache"
    if ! { [[ -f $pem ]] && echo "$ca_sha  $pem" | sha256sum -c --status; }; then
        curl -sSfL --retry 4 --retry-all-errors -o "$pem.part" "$ca_url" ||
            curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$pem.part" "$ca_url" ||
            { echo "cacerts.sh: download failed for $ca_url" >&2; exit 1; }
        echo "$ca_sha  $pem.part" | sha256sum -c --status || { echo "cacerts.sh: sha256 mismatch for $ca_url" >&2; exit 1; }
        mv "$pem.part" "$pem"
    fi
fi
mkdir -p "$out"
python3 - "$pem" "$out/ca.der.tmp" "$out/ca.idx.tmp" <<'PY'
import base64, re, struct, sys

def tlv(b, at):
    tag = b[at]
    n = b[at + 1]
    h = 2
    if n & 0x80:
        k = n & 0x7f
        if k < 1 or k > 3:
            raise ValueError("length")
        n = int.from_bytes(b[at + 2:at + 2 + k], "big")
        h += k
    if at + h + n > len(b):
        raise ValueError("short")
    return tag, at + h, at + h + n

def subject(der):
    tag, s, e = tlv(der, 0)
    tag, s, e = tlv(der, s)
    at = s
    if der[at] == 0xa0:
        at = tlv(der, at)[2]
    for _ in range(4):
        at = tlv(der, at)[2]
    tag, s, e = tlv(der, at)
    if tag != 0x30:
        raise ValueError("subject")
    return der[at:e]

def fnv(b):
    h = 0x811c9dc5
    for x in b:
        h = ((h ^ x) * 0x01000193) & 0xffffffff
    return h

pem = open(sys.argv[1]).read()
blocks = re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", pem, re.S)
der = b""
rows = []
for blk in blocks:
    d = base64.b64decode("".join(blk.split()))
    if tlv(d, 0)[2] != len(d):
        raise SystemExit("cacerts.sh: a certificate with trailing bytes")
    rows.append((fnv(subject(d)), len(der), len(d)))
    der += d
if not rows:
    raise SystemExit("cacerts.sh: no certificates in %s" % sys.argv[1])
rows.sort()
with open(sys.argv[2], "wb") as f:
    f.write(der)
with open(sys.argv[3], "wb") as f:
    f.write(b"FDCA1\0\0\0" + struct.pack("<II", len(rows), len(der)))
    for r in rows:
        f.write(struct.pack("<III", *r))
print("cacerts.sh: %d roots, %d bytes" % (len(rows), len(der)))
PY
mv "$out/ca.der.tmp" "$out/ca.der"
mv "$out/ca.idx.tmp" "$out/ca.idx"
