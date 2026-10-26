sig_test_pem() {
    local k
    k=$(printf %s "$1" | sha256sum | cut -c1-64)
    printf 'asn1=SEQUENCE:ec\n[ec]\nv=INTEGER:1\nk=FORMAT:HEX,OCTETSTRING:%s\np=EXPLICIT:0,OID:prime256v1\n' "$k" > "$2.cnf"
    openssl asn1parse -genconf "$2.cnf" -out "$2.der" -noout
    openssl ec -inform DER -in "$2.der" -out "$2" 2> /dev/null
    rm -f "$2.cnf" "$2.der"
}

sig_point() {
    openssl ec -in "$1" -pubout -outform DER 2> /dev/null | tail -c 65 | od -An -v -tx1 | tr -d ' \n'
}

sig_key_id() {
    printf %s "$1" | python3 -c 'import sys, hashlib; print(hashlib.sha256(bytes.fromhex(sys.stdin.read())).hexdigest()[:16])'
}

sig_raw() {
    local pem=$1 tag=$2 body=$3 out=$4
    { printf '%s\0' "$tag"; cat "$body"; } > "$out.msg"
    openssl pkeyutl -sign -inkey "$pem" -rawin -digest sha256 -pkeyopt nonce-type:1 -in "$out.msg" -out "$out.der"
    python3 - "$out.der" "$out" <<'PY'
import sys
d = open(sys.argv[1], "rb").read()


def item(b, at, tag):
    if b[at] != tag:
        raise SystemExit("sigraw: not DER")
    n = b[at + 1]
    at += 2
    if n & 0x80:
        k = n & 0x7F
        n = int.from_bytes(b[at:at + k], "big")
        at += k
    return b[at:at + n], at + n


seq, end = item(d, 0, 0x30)
if end != len(d):
    raise SystemExit("sigraw: trailing DER bytes")
r, at = item(seq, 0, 0x02)
s, at = item(seq, at, 0x02)
if at != len(seq):
    raise SystemExit("sigraw: trailing DER bytes")
out = b""
for v in (r, s):
    v = v.lstrip(b"\0")
    if len(v) > 32:
        raise SystemExit("sigraw: integer over 32 bytes")
    out += v.rjust(32, b"\0")
open(sys.argv[2], "wb").write(out)
PY
    rm -f "$out.msg" "$out.der"
}

sig_pem() {
    local test=$1 seed=$2 pem=$3 w=$4
    if ((test)); then
        sig_test_pem "$seed" "$w/key.pem"
        echo "$w/key.pem"
        return 0
    fi
    [[ -f $pem && ! -L $pem ]] || { echo "sigraw: no key $pem" >&2; return 1; }
    [[ $(stat -c %a "$pem") == 600 ]] || { echo "sigraw: $pem is not mode 600" >&2; return 1; }
    echo "$pem"
}

sig_key() {
    local pem=$1 dir=$2 point id
    point=$(sig_point "$pem")
    id=$(sig_key_id "$point")
    [[ -f $dir/$id.pub && $(tr -d '\n' < "$dir/$id.pub") == "$point" ]] ||
        { echo "sigraw: key $id is not in $dir" >&2; return 1; }
    echo "$id"
}
