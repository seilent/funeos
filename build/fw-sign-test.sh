#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
fwsig=${FUNEOS_FWSIG:-$repo/player/out/v1/host/funeos-fwsig-test}
fwsig_r1=${FUNEOS_FWSIG_R1:-$repo/player/out/r1/host/funeos-fwsig-test}
for f in "$fwsig" "$fwsig_r1"; do
    [[ -x $f ]] || { echo "fw-sign-test: no $f, run BOARD=v1 and BOARD=r1 player/build.sh host" >&2; exit 1; }
done
mkdir -p "$repo/bench/out"
s=$(mktemp -d "$repo/bench/out/fwsign.XXXXXX") || exit 1
pass=0
fail=0
ok() {
    local what=$1
    shift
    if "$@" > "$s/out.log" 2>&1; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL $what"
        cat "$s/out.log"
    fi
    [[ $1 == has ]] || mv "$s/out.log" "$s/last.log"
}
no() {
    local what=$1
    shift
    if "$@" > "$s/out.log" 2>&1; then
        fail=$((fail + 1))
        echo "FAIL $what: it passed"
    else
        pass=$((pass + 1))
    fi
    mv "$s/out.log" "$s/last.log"
}
has() { grep -q "$1" "$s/last.log"; }

mkdir -p "$s/bin" "$s/proton"
cat > "$s/bin/proton-drive" <<'EOF'
#!/usr/bin/env bash
r=${FAKE_PROTON:?}
[[ $1 == fs ]] || exit 2
shift
case $1 in
    info) [[ -e $r/$2 ]] ;;
    upload)
        shift
        while [[ $1 == -* ]]; do shift 2; done
        mkdir -p "$r/$2"
        [[ -e $r/$2/${1##*/} ]] || cp "$1" "$r/$2/"
        ;;
    download)
        if [[ -n ${FAKE_PROTON_BAD:-} ]]; then
            echo other > "$3/${2##*/}"
        else
            cp "$r/$2" "$3/"
        fi
        ;;
    *) exit 2 ;;
esac
EOF
chmod 755 "$s/bin/proton-drive"
backup() {
    env FUNEOS_KEY_HOST="local:$s/host" FUNEOS_PROTON_DRIVE="$s/bin/proton-drive" \
        FAKE_PROTON="$s/proton" "$@"
}

pull() { backup env FUNEOS_KEY_LOCAL="$s/laptop" "$repo/build/key-pull.sh" "$@"; }

mkdir -p "$s/repo/build"
cp -r "$repo/build/fw-keys" "$repo/build/svc-keys" "$repo/build/svc-index-keys" "$s/repo/build/"
ok "key-make writes a key and its public point" env FUNEOS_KEY_REPO="$s/repo" "$repo/build/key-make.sh" funeos-svc-index-next "$s/ks"
id=$(awk '{for (i = 1; i <= NF; i++) if ($i == "id") print $(i + 1)}' "$s/last.log" | tr -d ,)
ok "the public point is in the table" test -f "$s/repo/build/svc-index-keys/$id.pub"
ok "the key file is 600 in a 700 dir" test "$(stat -c %a "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem") $(stat -c %a "$s/ks/funeos-svc-index-next")" = "600 700"
ok "the table still generates" python3 "$repo/player/sig/keys.py" "$s/repo/build" "$s/keys.inc"
no "key-make never overwrites" env FUNEOS_KEY_REPO="$s/repo" "$repo/build/key-make.sh" funeos-svc-index-next "$s/ks"
ok "key-make never overwrites: the reason" has "exists, never overwrite a key"
no "key-make refuses another name" env FUNEOS_KEY_REPO="$s/repo" "$repo/build/key-make.sh" funeos-other "$s/ks"
ok "key-make refuses another name: the reason" has "name funeos-other, want"
cp "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem" "$s/next.pem"
no "a next key backup without Proton fails" backup env FUNEOS_KEY_PROTON=none "$repo/build/key-backup.sh" \
    funeos-svc-index-next "$s/ks"
ok "a next key backup without Proton fails: the reason" has "nothing staged, the private key stays"
ok "a failed next backup keeps the private key" test -f "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem"
ok "a failed next backup leaves no tar on this host" test -z "$(find "$s/ks" -name '*.tar')"
no "a next key backup whose Proton copy reads back other bytes fails" backup env FAKE_PROTON_BAD=1 \
    "$repo/build/key-backup.sh" funeos-svc-index-next "$s/ks"
ok "a next key backup whose Proton copy reads back other bytes fails: the reason" has "never overwrite a backup"
ok "a bad Proton copy: the key kept" test -f "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem"
ok "a bad Proton copy: no staging dir and no next tar left" test -z "$(find "$s/ks" -name '.backup.*' -o -name '*-next-key-*.tar')"
no "a bad Proton copy: key-pull refuses" pull funeos-svc-index-next local "$s/ks"
ok "a bad Proton copy: key-pull refuses: the reason" has "found: none"
mkdir -p "$s/host"
mv "$s/host/funeos-svc-index-next-key-$(date +%F).tar" "$s/host.keep"
echo other > "$s/host/funeos-svc-index-next-key-$(date +%F).tar"
no "a backup host that already holds the name with other bytes fails" backup "$repo/build/key-backup.sh" \
    funeos-svc-index-next "$s/ks"
ok "a backup host that already holds the name with other bytes fails: the reason" has "host/funeos-svc-index-next-key-.* want"
ok "an other host copy: no staging dir and no next tar left" test -z "$(find "$s/ks" -name '.backup.*' -o -name '*-next-key-*.tar')"
no "an other host copy: key-pull refuses" pull funeos-svc-index-next local "$s/ks"
ok "an other host copy: key-pull refuses: the reason" has "found: none"
mv "$s/host.keep" "$s/host/funeos-svc-index-next-key-$(date +%F).tar"
ok "a next key backup stages it, the copies of the failed runs taken as equal" backup "$repo/build/key-backup.sh" funeos-svc-index-next "$s/ks"
st=$(ls "$s/ks/".backup.*/*.tar)
ok "staged: the key stays until the laptop has it" test -f "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem"
ok "staged: the host and Proton copies equal the staged tar" sh -c "cmp '$st' '$s/host/${st##*/}' && cmp '$st' '$s/proton/my-files/Keys/Signing/${st##*/}'"
no "staged: a second backup is refused" backup "$repo/build/key-backup.sh" funeos-svc-index-next "$s/ks"
ok "staged: a second backup is refused: the reason" has "waits for key-pull.sh on the laptop"
ok "staged: staged.ok holds the sum and the copies" grep -qx "sum $(sha256sum < "$st" | cut -c1-64)" "${st%/*}/staged.ok"
mv "${st%/*}/staged.ok" "$s/staged.keep"
no "pull: a stage with no staged.ok is refused" pull funeos-svc-index-next local "$s/ks"
ok "pull: a stage with no staged.ok is refused: the reason" has "no staged.ok beside"
mv "$s/staged.keep" "${st%/*}/staged.ok"
cp "$s/host/${st##*/}" "$s/host.keep"
echo tampered > "$s/host/${st##*/}"
no "pull: a backup host copy changed after the stage is refused" pull funeos-svc-index-next local "$s/ks"
ok "pull: a backup host copy changed after the stage is refused: the reason" has "the backup host copy .* want"
ok "pull refused: the key stays" test -f "$s/ks/funeos-svc-index-next/funeos-svc-index-next.pem"
mv "$s/host.keep" "$s/host/${st##*/}"
no "pull: a Proton copy that reads back other bytes is refused" backup env FAKE_PROTON_BAD=1 FUNEOS_KEY_LOCAL="$s/laptop" \
    "$repo/build/key-pull.sh" funeos-svc-index-next local "$s/ks"
ok "pull: a Proton copy that reads back other bytes is refused: the reason" has "the Proton copy .* want"
ok "pull refused: no laptop copy kept" test -z "$(find "$s/laptop" -name '*.tar' 2> /dev/null)"
ok "key-pull from a fake host" pull funeos-svc-index-next local "$s/ks"
t=$(ls "$s/laptop/"*.tar)
ok "pull: the laptop copy holds the key" sh -c "tar -xOf '$t' funeos-svc-index-next/funeos-svc-index-next.pem | cmp - '$s/next.pem'"
ok "pull: the laptop copy is 600 in a 700 dir" test "$(stat -c %a "$t") $(stat -c %a "$s/laptop")" = "600 700"
ok "pull: no private key, no tar and no staging dir left on the host" test -z "$(find "$s/ks" -name '*.pem' -o -name '*.tar' -o -name '.backup.*')"
ok "pull: the key dir is gone" test ! -e "$s/ks/funeos-svc-index-next"
no "pull: nothing staged is refused" pull funeos-svc-index-next local "$s/ks"
ok "pull: nothing staged is refused: the reason" has "found: none"
no "pull: a current key name is refused" pull funeos-svc local "$s/ks"
ok "pull: a current key name is refused: the reason" has "is not a funeOS next key"
ok "key-make a current key" env FUNEOS_KEY_REPO="$s/repo" "$repo/build/key-make.sh" funeos-svc "$s/ks"
mkdir -p "$s/proton/my-files/Keys/Signing"
: > "$s/proton/my-files/Keys/Signing/funeos-svc-key-$(date +%F).tar"
no "a Proton copy of the same name is never overwritten" backup "$repo/build/key-backup.sh" funeos-svc "$s/ks"
ok "Proton overwrite: the reason" has "never overwrite"
rm -f "$s/proton/my-files/Keys/Signing/funeos-svc-key-$(date +%F).tar" "$s/ks/backup/"funeos-svc-key-*.tar
rm -rf "${s:?}/host"
ok "a current key backup" backup "$repo/build/key-backup.sh" funeos-svc "$s/ks"
ok "current: the key stays" test -f "$s/ks/funeos-svc/funeos-svc.pem"
ok "current: the backup tar on this host" test -n "$(ls "$s/ks/backup/"funeos-svc-key-*.tar)"
ok "current: a second backup the same day with the same key passes" backup "$repo/build/key-backup.sh" funeos-svc "$s/ks"
echo changed >> "$s/ks/funeos-svc/funeos-svc.pem"
no "current: a changed key the same day is refused" backup "$repo/build/key-backup.sh" funeos-svc "$s/ks"
ok "current: the refusal names the backup" has "never overwrite"

git init -q "$s/git"
git -C "$s/git" -c user.name=t -c user.email=t@t commit -q --allow-empty -m one
for v in v9.0.0 v9.0.1 v10.0.0 v11.0.0; do git -C "$s/git" tag "$v"; done
git -C "$s/git" -c user.name=t -c user.email=t@t commit -q --allow-empty -m two
git -C "$s/git" tag v9.0.2
rev=$(git -C "$s/git" rev-parse v9.0.0)
python3 "$repo/build/fwstate.py" test-key --seed funeos-fw-test-1 --out "$s/test.pem"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$s/other.pem" 2> /dev/null
mirror() {
    local m=$s/$1
    mkdir -p "$m/work/out" "$m/build/fw-keys" "$m/build/svc-keys" "$m/build/svc-index-keys"
    cp "$repo/build/fw-keys/test/"*.pub "$m/build/fw-keys/"
    printf 'rev %s\nversion %s\nutc 1792800000\n' "${3:-$rev}" "$2" > "$m/.funeos-release"
    head -c 300000 /dev/zero | tr '\0' 'x' > "$m/work/out/v1.upt"
    head -c 200000 /dev/zero | tr '\0' 'y' > "$m/work/out/r1.upt"
}
sign() {
    local f=$fwsig
    [[ $2 == r1 ]] && f=$fwsig_r1
    env FUNEOS_SIGN_KEY="${key:-$s/test.pem}" FUNEOS_SIGN_LEDGER="$s/signed.txt" FUNEOS_SIGN_REVIEW="$s/review" \
        FUNEOS_SIGN_GIT="$s/git" FUNEOS_FWSIG="$f" FUNEOS_SIGN_ROTATION="${rotation:-0}" "$repo/build/fw-sign.sh" "$@"
}
mirror a v9.0.0
mirror b v9.0.0
no "a tag with no patch" sign v9.0 v1 "$s/a" "$s/b"
ok "a tag with no patch: the reason" has "v9.0 is not an exact"
no "a tag with a suffix" sign v9.0.0-rc1 v1 "$s/a" "$s/b"
ok "a tag with a suffix: the reason" has "v9.0.0-rc1 is not an exact"
no "one mirror twice" sign v9.0.0 v1 "$s/a" "$s/a"
ok "one mirror twice: the reason" has "the two mirrors are one dir"
mirror c v9.0.1
no "a mirror of another version" sign v9.0.0 v1 "$s/a" "$s/c"
ok "a mirror of another version: the reason" has "was not built from git archive v9.0.0"
mirror d v9.0.0
echo y >> "$s/d/work/out/v1.upt"
no "unequal images" sign v9.0.0 v1 "$s/a" "$s/d"
ok "unequal images: the reason" has "images differ"
key=$s/other.pem no "a key not in the mirror's fw-keys" sign v9.0.0 v1 "$s/a" "$s/b"
ok "a key not in the mirror's fw-keys: the reason" has "is not in .*/a/build/fw-keys"
mirror w1 v9.0.2
mirror w2 v9.0.2
no "mirrors whose rev is not the tag's" sign v9.0.2 v1 "$s/w1" "$s/w2"
ok "the tag rev: the reason" has "the tag v9.0.2 is"
mirror x1 v9.0.3
mirror x2 v9.0.3
no "a tag not in the git dir" sign v9.0.3 v1 "$s/x1" "$s/x2"
ok "a tag not in the git dir: the reason" has "no tag v9.0.3 in"
ok "signs v1" sign v9.0.0 v1 "$s/a" "$s/b"
ok "the statement checks with funeos-fwsig" "$fwsig" "$s/a/work/out/v1.upt" "$s/a/work/out/v1.upt.sig" 9000000
ok "the statement is copied to the second mirror" cmp "$s/a/work/out/v1.upt.sig" "$s/b/work/out/v1.upt.sig"
ok "the sums for review" grep -q "v1.upt.sig" "$s/review/v9.0.0/sums-v1.txt"
ok "the ledger line" grep -q "^v9.0.0 v1 9000000 f35ad3afb9592032 " "$s/signed.txt"
ok "the same tag signs r1" sign v9.0.0 r1 "$s/a" "$s/b"
ok "the r1 statement checks" "$fwsig_r1" "$s/a/work/out/r1.upt" "$s/a/work/out/r1.upt.sig" 9000000
ok "the r1 ledger line" grep -q "^v9.0.0 r1 9000000 " "$s/signed.txt"
no "v1 again on the same tag" sign v9.0.0 v1 "$s/a" "$s/b"
ok "v1 again: the reason" has "already signed for v1"
mirror e v11.0.0
mirror f v11.0.0
no "a jump of two majors" sign v11.0.0 v1 "$s/e" "$s/f"
ok "a jump: the reason" has "jumps more than one major"
mirror g v9.0.1
mirror h v9.0.1
cp "$s/repo/build/svc-index-keys/$id.pub" "$s/g/build/svc-index-keys/"
no "the key tables differ between the mirrors" sign v9.0.1 v1 "$s/g" "$s/h"
ok "the key tables differ between the mirrors: the reason" has "the mirrors' key tables differ"
cp "$s/repo/build/svc-index-keys/$id.pub" "$s/h/build/svc-index-keys/"
no "a key table change since the newest line" sign v9.0.1 v1 "$s/g" "$s/h"
ok "a key table change: the reason" has "key tables changed"
rotation=1 ok "a planned rotation signs" sign v9.0.1 v1 "$s/g" "$s/h"
mirror i v10.0.0
mirror j v10.0.0
cp "$s/repo/build/svc-index-keys/$id.pub" "$s/i/build/svc-index-keys/"
cp "$s/repo/build/svc-index-keys/$id.pub" "$s/j/build/svc-index-keys/"
ok "one major up signs" sign v10.0.0 v1 "$s/i" "$s/j"
ok "r1 compares its seq with its own last line" sign v10.0.0 r1 "$s/i" "$s/j"
echo "fw-sign-test: $pass passed, $fail failed"
((fail == 0)) || { echo "fw-sign-test: scratch kept in $s"; exit 1; }
rm -rf "${s:?}"
