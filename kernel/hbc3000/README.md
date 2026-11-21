# HBC3000

`hbc3000.fw` is the V1's HBC3000 (GW1N-1) configuration, built from `hbc3000.v` and `hbc3000.cst`.
`kernel/build-in.sh` copies it into the image and checks its md5, 2b0eed552328c5103c8484bff2d7533e.

Rebuild with yowasp-yosys 0.71.0.0.post1285, yowasp-nextpnr-himbaechel-gowin 0.11.1.89.post871.dev0 and apycula 0.35:

    yowasp-yosys -q -p "read_verilog hbc3000.v; synth_gowin -nowidelut -top hbc3000 -json syn.json"
    yowasp-nextpnr-himbaechel-gowin --json syn.json --write pnr.json --device GW1N-LV1QN48C6/I5 \
        --vopt family=GW1N-1 --vopt cst=hbc3000.cst --vopt sspi_as_gpio --freq 49.152
    gowin_pack -d GW1N-1 --jtag_as_gpio --sspi_as_gpio --mspi_as_gpio --ready_as_gpio --done_as_gpio \
        --reconfign_as_gpio -o pack.fs pnr.json
    python3 post.py pack.fs hbc3000.fs hbc3000.fw pins.tsv

`post.py` sets the configuration option bits, clears the unused IO sites, and writes the user code and the 256 byte
page container the driver loads.
