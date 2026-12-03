#!/bin/sh
set -eu
yosys=0.71.0.0.post1285
nextpnr=0.11.1.89.post871.dev0
apycula=0.35
md5=e4084b85f704bb0c4e39ce9797ea6673
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: kernel/hbc3000/build.sh OUT_DIR}
mkdir -p "$out"
cd "$out"
python3 -m venv venv
venv/bin/pip install -q "yowasp-yosys==$yosys" "yowasp-nextpnr-himbaechel-gowin==$nextpnr" "apycula==$apycula"
venv/bin/yowasp-yosys -q -p "read_verilog $here/hbc3000.v; synth_gowin -nowidelut -top hbc3000 -json syn.json"
venv/bin/python "$here/inject.py" "$here/mclk-route.txt" "$here/hbc3000.cst" syn.json syn_route.json
venv/bin/yowasp-nextpnr-himbaechel-gowin --json syn_route.json --write pnr.json --device GW1N-LV1QN48C6/I5 \
    --vopt family=GW1N-1 --vopt cst="$here/hbc3000.cst" --vopt sspi_as_gpio --freq 49.152
venv/bin/gowin_pack -d GW1N-1 --jtag_as_gpio --sspi_as_gpio --mspi_as_gpio --ready_as_gpio --done_as_gpio \
    --reconfign_as_gpio -o pack.fs pnr.json
venv/bin/python "$here/post.py" pack.fs hbc3000.fs hbc3000.fw "$here/pins.tsv" 9e5c
[ "$(md5sum < hbc3000.fw | cut -c1-32)" = "$md5" ] || { echo "build.sh: hbc3000.fw is not $md5" >&2; exit 1; }
echo "build.sh: $out/hbc3000.fw $md5"
