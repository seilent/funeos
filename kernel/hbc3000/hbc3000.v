module hbc3000 #(
    parameter MARKER_CHECK = 1
) (
    input  spi_cs,
    input  spi_clk,
    input  spi_d,
    input  run_line,
    inout  osc_a_en,
    inout  osc_b_en,
    input  osc_a,
    input  osc_b,
    input  soc_data,
    input  bclk_in,
    output soc_bclk,
    output soc_lrck,
    output dac_mclk,
    output dac_sclk,
    output dac_l_lrck,
    output dac_l_data,
    output dac_r_lrck,
    output dac_r_data,
    output spdif,
    output g0_0,
    output g0_1,
    output g0_2,
    output g0_3,
    output g0_4,
    output g0_5,
    output g0_6,
    inout  g0_7,
    output g0_8,
    output g0_9,
    output g1_0,
    inout  g1_1,
    inout  g1_2,
    inout  g1_3,
    inout  g1_4,
    inout  g1_5,
    inout  g1_6,
    output g1_7,
    output g1_8,
    output g1_9
);
    function [15:0] rev16(input [15:0] x);
        integer i;
        for (i = 0; i < 16; i = i + 1)
            rev16[i] = x[15 - i];
    endfunction

    function [31:0] rev32(input [31:0] x);
        integer i;
        for (i = 0; i < 32; i = i + 1)
            rev32[i] = x[31 - i];
    endfunction

    wire cs = spi_cs, sck = spi_clk, sd = spi_d, run_raw = run_line;

    reg [11:0] s = 12'd0;
    always @(posedge sck)
        s <= cs ? 12'd0 : {s[10:0], sd};

    wire w0 = s[11:10] == 2'd0;
    wire w1 = s[11:10] == 2'd1;
    wire w2 = s[11:10] == 2'd2;
    wire w3 = s[11:10] == 2'd3;
    wire [3:0] dw = s[6:3];

    reg xsel = 1'b0, cm8 = 1'b0, cm7 = 1'b0, d5 = 1'b0, d4 = 1'b0, d2or4 = 1'b0, w0t = 1'b0;
    reg [2:0] code = 3'd0;
    reg [3:0] n = 4'd0;
    reg [9:0] gpo0 = 10'd0, gpo1 = 10'd0;
    reg mpd_n = 1'b0, xpd1 = 1'b0, xpd2 = 1'b0;
    always @(posedge cs) begin
        if (w0) begin
            xsel <= s[9];
            cm8 <= s[8];
            cm7 <= s[7];
            code <= s[2:0];
            d5 <= dw == 4'd5;
            d4 <= dw == 4'd4;
            d2or4 <= dw == 4'd2 || dw == 4'd4;
            n <= (dw == 4'd0 || dw == 4'd5) ? 4'd0 : {dw[2:0], 1'b0} - 4'd1;
            w0t <= ~w0t;
        end
        if (w1)
            gpo0 <= s[9:0];
        if (w2)
            gpo1 <= s[9:0];
        if (w3) begin
            mpd_n <= ~s[9];
            xpd1 <= s[8];
            xpd2 <= s[7];
        end
    end

    wire mpd = ~mpd_n;
    wire osc = ~mpd & (xsel ? osc_b : osc_a);
    wire osc_clk;
    DCS #(.DCS_MODE("RISING")) osc_dcs (.CLK0(osc_a), .CLK1(osc_b), .CLK2(1'b0), .CLK3(1'b0), .SELFORCE(1'b0),
        .CLKSEL({2'b00, xsel & ~mpd, ~xsel & ~mpd}), .CLKOUT(osc_clk));
    (* keep *) wire [1:0] mpds;
    DFFNP #(.INIT(1'b1)) mpds0_ff (.D(1'b0), .CLK(osc_clk), .PRESET(mpd), .Q(mpds[0]));
    DFFNP #(.INIT(1'b1)) mpds1_ff (.D(mpds[0]), .CLK(osc_clk), .PRESET(mpd), .Q(mpds[1]));
    wire mpdx = mpds[1];

    reg run0 = 1'b0, run = 1'b0;
    always @(posedge osc_clk) begin
        run0 <= run_raw;
        run <= run0;
    end
    wire run48;
    DFF #(.INIT(1'b0)) run48_ff (.D(run0), .CLK(osc_clk), .Q(run48));

    reg [3:0] cnt = 4'd0;
    reg tog = 1'b0;
    always @(negedge osc_clk)
        if (!run) begin
            cnt <= 4'd0;
            tog <= 1'b0;
        end else if (cnt == n) begin
            cnt <= 4'd0;
            tog <= ~tog;
        end else
            cnt <= cnt + 4'd1;
    wire bclk = d5 ? osc : tog;

    wire bclk48 = bclk_in & run48;
    reg ireg = 1'b0, s0 = 1'b0;
    always @(posedge bclk48)
        ireg <= run48 & soc_data;
    always @(negedge bclk48)
        s0 <= ireg;
    reg [5:0] sc_m = 6'd0, sc_s = 6'd0;
    reg [64:1] m = 64'd0;
    reg [63:1] ms = 63'd0;
    always @(posedge bclk48 or negedge run)
        if (!run) begin
            sc_m <= 6'd0;
            m <= 64'd0;
        end else begin
            sc_m <= sc_s + 6'd1;
            m <= {ms, s0};
        end
    always @(negedge bclk48 or negedge run)
        if (!run) begin
            sc_s <= 6'd0;
            ms <= 63'd0;
        end else begin
            sc_s <= sc_m;
            ms <= m[63:1];
        end
    reg [63:0] cap = 64'd0;
    reg cap_t = 1'b0;
    always @(negedge bclk48)
        if (run && sc_m == 6'd2) begin
            cap <= m;
            cap_t <= ~cap_t;
        end
    reg [2:0] cap_so = 3'd0;
    reg [63:0] capo = 64'd0;
    always @(negedge osc_clk) begin
        cap_so <= {cap_so[1:0], cap_t};
        if (cap_so[2] ^ cap_so[1])
            capo <= cap;
    end

    wire pcm = code == 3'd0;
    wire dop = code[1] & ~code[2];
    wire dsd = dop | code == 3'd4;
    wire pcmrun = run & pcm;
    wire dsdrun = run & dsd;

    wire at_n = cnt == n;
    wire rise_b = d5 | (~tog & at_n);
    reg [5:0] dc = 6'd0;
    reg [31:0] snl = 32'd0, snr = 32'd0;
    reg [4:0] idx = 5'd0;
    always @(negedge osc_clk)
        if (!pcmrun)
            dc <= 6'd0;
        else if (rise_b)
            dc <= dc + 6'd1;
    wire idxld;
    LUT3 #(.INIT(8'h80)) idxld_lut (.I0(rise_b), .I1(pcm), .I2(run), .F(idxld));
    always @(negedge osc_clk)
        if (idxld)
            idx <= dc[4:0];
    wire dcz = dc == 6'd0;
    wire pcmld;
    LUT4 #(.INIT(16'h8000)) pcmld_lut (.I0(pcm), .I1(rise_b), .I2(dcz), .I3(run), .F(pcmld));
    always @(negedge osc_clk)
        if (pcmld) begin
            snl <= rev32(capo[63:32]);
            snr <= rev32(capo[31:0]);
        end

    wire fall_b = d5 | (tog & at_n);
    reg q0 = 1'b0, dsdclk = 1'b0;
    always @(negedge osc_clk)
        if (!dsdrun) begin
            q0 <= 1'b0;
            dsdclk <= 1'b0;
        end else if (fall_b) begin
            q0 <= ~q0;
            if (q0)
                dsdclk <= ~dsdclk;
        end
    wire en_dsd = fall_b & q0 & ~dsdclk;
    reg [3:0] qc = 4'd0;
    always @(negedge osc_clk)
        if (!dsdrun)
            qc <= 4'd0;
        else if (en_dsd)
            qc <= qc + 4'd1;
    wire dl = &qc;
    wire [7:0] mk = capo[63:56];
    reg [7:0] mk_last = 8'd0;
    wire mkx = q0 & ~dsdclk & dl;
    wire mkld;
    LUT4 #(.INIT(16'hE0A0)) mkld_lut (.I0(d5), .I1(tog), .I2(mkx), .I3(at_n), .F(mkld));
    always @(negedge osc_clk)
        if (!dsdrun)
            mk_last <= 8'd0;
        else if (mkld)
            mk_last <= mk;
    wire mk_ok = !MARKER_CHECK || (mk == capo[31:24] && (mk == 8'h05 || mk == 8'hfa) && mk != mk_last);
    wire [15:0] lp = mk_ok ? rev16(capo[55:40]) : 16'h9696;
    wire [15:0] rp = mk_ok ? rev16(capo[23:8]) : 16'h9696;
    reg [15:0] tlq = 16'd0, ilq = 16'd0;
    wire [15:0] tl = tlq ^ 16'h9696, il = ilq ^ 16'h9696;
    always @(negedge osc_clk)
        if (!dsdrun) begin
            tlq <= 16'd0;
            ilq <= 16'd0;
        end else if (en_dsd) begin
            if (dl) begin
                tlq <= lp ^ 16'h9696;
                ilq <= ~lp ^ 16'h9696;
            end else begin
                tlq <= {1'b0, tl[15:1]} ^ 16'h9696;
                ilq <= {1'b0, il[15:1]} ^ 16'h9696;
            end
        end
    reg [15:0] trq = 16'd0, irq = 16'd0;
    wire [15:0] tr = trq ^ 16'h9696, ir = irq ^ 16'h9696;
    wire fbq = fall_b & q0;
    wire dsdld;
    LUT4 #(.INIT(16'h2000)) dsdld_lut (.I0(dsd), .I1(dsdclk), .I2(run), .I3(fbq), .F(dsdld));
    always @(negedge osc_clk)
        if (dsdld) begin
            if (dl) begin
                trq <= rp ^ 16'h9696;
                irq <= ~rp ^ 16'h9696;
            end else begin
                trq <= {1'b0, tr[15:1]} ^ 16'h9696;
                irq <= {1'b0, ir[15:1]} ^ 16'h9696;
            end
        end

    reg [3:0] w0s = 4'd0;
    reg [2:0] mcode = 3'd0;
    reg mcm7 = 1'b0, mcm8 = 1'b0;
    always @(posedge osc_clk) begin
        w0s <= {w0s[2:0], w0t};
        if (w0s[3] ^ w0s[2]) begin
            mcode <= code;
            mcm7 <= cm7;
            mcm8 <= cm8;
        end
    end
    wire code1 = mcode == 3'd1;
    reg h1 = 1'b0;
    reg [1:0] h0 = 2'd0;
    always @(posedge osc_clk) begin
        h1 <= (mcm7 & ~mcm8 & ~code1) ? ~h1 : 1'b0;
        h0 <= (~mcm7 & mcm8 & ~code1) ? h0 + 2'd1 : 2'd0;
    end

    reg sp_x0 = 1'b0, sp_x1 = 1'b0, sp_x2 = 1'b0, sp_x3 = 1'b0, sp_x4 = 1'b0, sp_x5 = 1'b0, sp_spclk_n = 1'b0, sp_cz0 = 1'b0;
    reg sp_cz1 = 1'b0, sp_strobe = 1'b0, sp_ch = 1'b1, sp_zr = 1'b0, sp_go = 1'b0, sp_nq = 1'b0, sp_sh = 1'b0, sp_bc0 = 1'b0;
    reg sp_bc1 = 1'b0, sp_bc2 = 1'b0, sp_bc3 = 1'b0, sp_ph = 1'b0, sp_p0 = 1'b0, sp_p1 = 1'b0, sp_fc0 = 1'b0, sp_fc1 = 1'b0;
    reg sp_fc2 = 1'b0, sp_fc3 = 1'b0, sp_fc4 = 1'b0, sp_fc5 = 1'b0, sp_fc6 = 1'b0, sp_fc7 = 1'b0, sp_fc8 = 1'b0, sp_bs = 1'b0;
    reg sp_chl = 1'b0, sp_e0 = 1'b0, sp_e1 = 1'b0, sp_e2 = 1'b0, sp_e3 = 1'b0, sp_e4 = 1'b0, sp_e5 = 1'b0, sp_e6 = 1'b0;
    reg sp_e7 = 1'b0, sp_e8 = 1'b0, sp_e9 = 1'b0, sp_e10 = 1'b0, sp_e11 = 1'b0, sp_e12 = 1'b0, sp_e13 = 1'b0, sp_o0 = 1'b0;
    reg sp_o1 = 1'b0, sp_o2 = 1'b0, sp_o3 = 1'b0, sp_o4 = 1'b0, sp_o5 = 1'b0, sp_o6 = 1'b0, sp_o7 = 1'b0, sp_o8 = 1'b0;
    reg sp_o9 = 1'b0, sp_o10 = 1'b0, sp_o11 = 1'b0, sp_par = 1'b0, sp_t0 = 1'b0, sp_t1 = 1'b0, sp_t2 = 1'b0, sp_t3 = 1'b0;
    reg sp_p2 = 1'b0, sp_p4 = 1'b0, sp_p5 = 1'b0, sp_spout = 1'b0, sp_snap8 = 1'b0, sp_snap9 = 1'b0, sp_snap10 = 1'b0, sp_snap11 = 1'b0;
    reg sp_snap12 = 1'b0, sp_snap13 = 1'b0, sp_snap14 = 1'b0, sp_snap15 = 1'b0, sp_snap16 = 1'b0, sp_snap17 = 1'b0, sp_snap18 = 1'b0, sp_snap19 = 1'b0;
    reg sp_snap20 = 1'b0, sp_snap21 = 1'b0, sp_snap22 = 1'b0, sp_snap23 = 1'b0, sp_snap24 = 1'b0, sp_snap25 = 1'b0, sp_snap26 = 1'b0, sp_snap27 = 1'b0;
    reg sp_snap28 = 1'b0, sp_snap29 = 1'b0, sp_snap30 = 1'b0, sp_snap31 = 1'b0, sp_snap40 = 1'b0, sp_snap41 = 1'b0, sp_snap42 = 1'b0, sp_snap43 = 1'b0;
    reg sp_snap44 = 1'b0, sp_snap45 = 1'b0, sp_snap46 = 1'b0, sp_snap47 = 1'b0, sp_snap48 = 1'b0, sp_snap49 = 1'b0, sp_snap50 = 1'b0, sp_snap51 = 1'b0;
    reg sp_snap52 = 1'b0, sp_snap53 = 1'b0, sp_snap54 = 1'b0, sp_snap55 = 1'b0, sp_snap56 = 1'b0, sp_snap57 = 1'b0, sp_snap58 = 1'b0, sp_snap59 = 1'b0;
    reg sp_snap60 = 1'b0, sp_snap61 = 1'b0, sp_snap62 = 1'b0, sp_snap63 = 1'b0;
    wire sp_spclk = !sp_spclk_n;
    wire sp_sprun = run & code[0] & !code[1] & !code[2];
    wire sp_spt = !(sp_x0 ^ d2or4) & !(sp_x1 ^ d4) & !sp_x2 & !sp_x3 & !sp_x4 & !sp_x5;
    wire sp_z = !sp_cz1 & !sp_cz0;
    wire sp_f15 = sp_bc0 & sp_bc1 & sp_bc2 & sp_bc3;
    wire sp_bz = !sp_bc0 & !sp_bc1 & !sp_bc2 & !sp_bc3;
    wire sp_b14 = !sp_bc0 & sp_bc1 & sp_bc2 & sp_bc3;
    wire sp_bstep = (!sp_sh & sp_go) | (sp_sh & !sp_ph);
    wire sp_fstep = (!sp_sh & sp_go) | (sp_nq & !sp_sh & sp_zr);
    wire sp_f4 = sp_fc3 & sp_fc2 & sp_fc1 & sp_fc0;
    wire sp_f7 = sp_f4 & sp_fc4 & sp_fc5 & sp_fc6;
    wire sp_fz = !sp_fc0 & !sp_fc1 & !sp_fc2 & !sp_fc3 & !sp_fc4 & !sp_fc5 & !sp_fc6 & !sp_fc7 & !sp_fc8;
    wire sp_cs = sp_fc5 & !sp_fc2 & !sp_fc6 & !sp_fc7 & !sp_fc8 & ((sp_fc4 & !sp_fc3 & sp_fc1) | (!sp_fc4 & sp_fc3 & !(sp_fc0 ^ sp_fc1)));
    wire sp_mid = (sp_bc2 ^ sp_bc1) | (!sp_bc2 & (sp_bc0 | sp_bc3)) | (sp_bc2 & !sp_bc3);
    wire sp_sstep = (sp_mid | (sp_go & !sp_sh)) & sp_bstep;
    wire sp_kk = sp_sh & (!sp_bs | !sp_bz);
    wire sp_w = !sp_bs & sp_chl;
    wire sp_eqp = !(sp_e0 ^ sp_par);
    wire sp_en = sp_spt & sp_spclk_n;
    wire sp_ensnap = sp_en & !sp_strobe & sp_cz1 & !sp_cz0 & !sp_ch;
    always @(posedge osc_clk)
        if (!sp_sprun) begin
            sp_x0 <= 1'b0;
            sp_x1 <= 1'b0;
            sp_x2 <= 1'b0;
            sp_x3 <= 1'b0;
            sp_x4 <= 1'b0;
            sp_x5 <= 1'b0;
        end else begin
            sp_x0 <= !sp_spt & !sp_x0;
            sp_x1 <= !sp_spt & (sp_x1 ^ sp_x0);
            sp_x2 <= !sp_spt & (sp_x2 ^ (sp_x1 & sp_x0));
            sp_x3 <= sp_x3 ^ (sp_x2 & sp_x1 & sp_x0);
            sp_x4 <= sp_x4 ^ (sp_x3 & sp_x2 & sp_x1 & sp_x0);
            sp_x5 <= sp_x5 ^ (sp_x4 & sp_x3 & sp_x2 & sp_x1 & sp_x0);
        end
    always @(posedge osc_clk)
        if (!sp_sprun) begin
            sp_spclk_n <= 1'b0;
        end else if (sp_spt) begin
            sp_spclk_n <= !(!sp_spclk);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_cz0 <= 1'b0;
            sp_cz1 <= 1'b0;
            sp_go <= 1'b0;
            sp_nq <= 1'b0;
            sp_sh <= 1'b0;
            sp_bc0 <= 1'b0;
            sp_ph <= 1'b0;
            sp_p0 <= 1'b0;
            sp_p1 <= 1'b0;
            sp_p2 <= 1'b0;
        end else if (sp_en) begin
            sp_cz0 <= !sp_cz0 & (!sp_z | !sp_sh);
            sp_cz1 <= (sp_cz0 & sp_cz1) | (!sp_cz0 & !sp_cz1 & (!sp_z | !sp_sh));
            sp_go <= sp_sh ? sp_go : (sp_zr & !sp_go & (sp_ch ^ sp_fc0));
            sp_nq <= !sp_sh & !sp_ph;
            sp_sh <= sp_sh ? (!sp_f15 | sp_ph) : sp_go;
            sp_bc0 <= sp_sh ? (sp_ph ? sp_bc0 : !sp_bc0) : (sp_go ? 1'b0 : sp_bc0);
            sp_ph <= (sp_sh | sp_ph) & (!sp_ph | sp_p0 | sp_p1);
            sp_p0 <= (sp_ph & !sp_p0) | (!sp_sh & !sp_ph & sp_p0);
            sp_p1 <= (sp_sh & !sp_ph) | (sp_p1 & sp_p0) | (!sp_p1 & !sp_p0 & sp_ph) | (sp_p1 & !sp_ph);
            sp_p2 <= (!sp_sh & !sp_ph & sp_p2) | (sp_sh & !sp_ph & sp_t3);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_strobe <= 1'b0;
        end else if (sp_en && ((!sp_cz1 & sp_cz0) | (sp_cz1 & !sp_cz0 & !sp_ch))) begin
            sp_strobe <= sp_cz1 & !sp_cz0;
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_ch <= 1'b1;
        end else if (sp_en && (!sp_cz1 & sp_cz0)) begin
            sp_ch <= !sp_ch;
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_zr <= 1'b0;
        end else if (sp_en && ((!sp_cz1 & sp_cz0) | (sp_z & !sp_sh))) begin
            sp_zr <= sp_z;
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_bc1 <= 1'b0;
            sp_bc2 <= 1'b0;
            sp_bc3 <= 1'b0;
            sp_t0 <= 1'b0;
            sp_t1 <= 1'b0;
            sp_t2 <= 1'b0;
            sp_t3 <= 1'b0;
        end else if (sp_en && (sp_bstep)) begin
            sp_bc1 <= sp_sh & (sp_bc1 ^ sp_bc0);
            sp_bc2 <= sp_sh & (sp_bc2 ^ (sp_bc1 & sp_bc0));
            sp_bc3 <= sp_sh & (sp_bc3 ^ (sp_bc2 & sp_bc1 & sp_bc0));
            sp_t0 <= !sp_kk | (!sp_bz & (sp_t0 | !sp_f15));
            sp_t1 <= (sp_sh & !((sp_f15 & sp_w) | (!sp_bz & !sp_e0) | (sp_w & sp_bz) | (sp_f15 & !sp_bz))) | (sp_f15 & sp_sh & sp_t1);
            sp_t2 <= sp_kk & (!sp_f15 | sp_t2);
            sp_t3 <= !((!sp_mid & sp_sh) | (sp_sh & !sp_o0)) | !((!sp_w & sp_eqp) | (!sp_bz & !sp_b14) | (!sp_w & !sp_b14) | (sp_eqp & !sp_bz)) | (sp_f15 & sp_t3);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_fc0 <= 1'b0;
            sp_fc1 <= 1'b0;
            sp_fc2 <= 1'b0;
            sp_fc3 <= 1'b0;
            sp_fc4 <= 1'b0;
            sp_fc5 <= 1'b0;
            sp_fc6 <= 1'b0;
            sp_fc7 <= 1'b0;
            sp_fc8 <= 1'b0;
        end else if (sp_en && (sp_fstep)) begin
            sp_fc0 <= sp_go & !sp_fc0;
            sp_fc1 <= sp_go & (sp_fc1 ^ sp_fc0);
            sp_fc2 <= sp_go & (sp_fc2 ^ (sp_fc1 & sp_fc0));
            sp_fc3 <= sp_go & (sp_fc3 ^ (sp_fc2 & sp_fc1 & sp_fc0));
            sp_fc4 <= sp_go & (sp_fc4 ^ sp_f4);
            sp_fc5 <= sp_go & (sp_fc5 ^ (sp_f4 & sp_fc4));
            sp_fc6 <= sp_go & (sp_fc6 ^ (sp_f4 & sp_fc4 & sp_fc5));
            sp_fc7 <= sp_go & (sp_f7 ? (!sp_fc7 & !sp_fc8) : sp_fc7);
            sp_fc8 <= sp_go & (sp_f7 ? (sp_fc7 & !sp_fc8) : sp_fc8);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_bs <= 1'b0;
            sp_chl <= 1'b0;
        end else if (sp_en && (sp_go & !sp_sh)) begin
            sp_bs <= sp_fz;
            sp_chl <= sp_ch;
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_e0 <= 1'b0;
            sp_e1 <= 1'b0;
            sp_e2 <= 1'b0;
            sp_e3 <= 1'b0;
            sp_e4 <= 1'b0;
            sp_e5 <= 1'b0;
            sp_e6 <= 1'b0;
            sp_e7 <= 1'b0;
            sp_e8 <= 1'b0;
            sp_e9 <= 1'b0;
            sp_e10 <= 1'b0;
            sp_e11 <= 1'b0;
            sp_e12 <= 1'b0;
            sp_e13 <= 1'b0;
            sp_o0 <= 1'b0;
            sp_o1 <= 1'b0;
            sp_o2 <= 1'b0;
            sp_o3 <= 1'b0;
            sp_o4 <= 1'b0;
            sp_o5 <= 1'b0;
            sp_o6 <= 1'b0;
            sp_o7 <= 1'b0;
            sp_o8 <= 1'b0;
            sp_o9 <= 1'b0;
            sp_o10 <= 1'b0;
            sp_o11 <= 1'b0;
            sp_par <= 1'b0;
        end else if (sp_en && (sp_sstep)) begin
            sp_e0 <= sp_sh ? sp_e1 : (sp_ch ? sp_snap40 : sp_snap8);
            sp_e1 <= sp_sh ? sp_e2 : (sp_ch ? sp_snap42 : sp_snap10);
            sp_e2 <= sp_sh ? sp_e3 : (sp_ch ? sp_snap44 : sp_snap12);
            sp_e3 <= sp_sh ? sp_e4 : (sp_ch ? sp_snap46 : sp_snap14);
            sp_e4 <= sp_sh ? sp_e5 : (sp_ch ? sp_snap48 : sp_snap16);
            sp_e5 <= sp_sh ? sp_e6 : (sp_ch ? sp_snap50 : sp_snap18);
            sp_e6 <= sp_sh ? sp_e7 : (sp_ch ? sp_snap52 : sp_snap20);
            sp_e7 <= sp_sh ? sp_e8 : (sp_ch ? sp_snap54 : sp_snap22);
            sp_e8 <= sp_sh ? sp_e9 : (sp_ch ? sp_snap56 : sp_snap24);
            sp_e9 <= sp_sh ? sp_e10 : (sp_ch ? sp_snap58 : sp_snap26);
            sp_e10 <= sp_sh ? sp_e11 : (sp_ch ? sp_snap60 : sp_snap28);
            sp_e11 <= sp_sh ? sp_e12 : (sp_ch ? sp_snap62 : sp_snap30);
            sp_e12 <= sp_sh & sp_e13;
            sp_e13 <= !sp_sh & sp_cs;
            sp_o0 <= sp_sh ? sp_o1 : (sp_ch ? sp_snap41 : sp_snap9);
            sp_o1 <= sp_sh ? sp_o2 : (sp_ch ? sp_snap43 : sp_snap11);
            sp_o2 <= sp_sh ? sp_o3 : (sp_ch ? sp_snap45 : sp_snap13);
            sp_o3 <= sp_sh ? sp_o4 : (sp_ch ? sp_snap47 : sp_snap15);
            sp_o4 <= sp_sh ? sp_o5 : (sp_ch ? sp_snap49 : sp_snap17);
            sp_o5 <= sp_sh ? sp_o6 : (sp_ch ? sp_snap51 : sp_snap19);
            sp_o6 <= sp_sh ? sp_o7 : (sp_ch ? sp_snap53 : sp_snap21);
            sp_o7 <= sp_sh ? sp_o8 : (sp_ch ? sp_snap55 : sp_snap23);
            sp_o8 <= sp_sh ? sp_o9 : (sp_ch ? sp_snap57 : sp_snap25);
            sp_o9 <= sp_sh ? sp_o10 : (sp_ch ? sp_snap59 : sp_snap27);
            sp_o10 <= sp_sh ? sp_o11 : (sp_ch ? sp_snap61 : sp_snap29);
            sp_o11 <= !sp_sh & (sp_ch ? sp_snap63 : sp_snap31);
            sp_par <= sp_sh & (sp_par ^ sp_e0 ^ sp_o0);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_p4 <= 1'b0;
            sp_p5 <= 1'b0;
            sp_spout <= 1'b0;
        end else if (sp_en && (sp_sh | sp_ph)) begin
            sp_p4 <= (sp_t2 & !sp_ph) | (sp_ph & sp_p2);
            sp_p5 <= sp_ph ? sp_p4 : sp_t1;
            sp_spout <= sp_spout ^ (sp_ph ? sp_p5 : sp_t0);
        end
    always @(posedge osc_clk or negedge sp_sprun)
        if (!sp_sprun) begin
            sp_snap8 <= 1'b0;
            sp_snap9 <= 1'b0;
            sp_snap10 <= 1'b0;
            sp_snap11 <= 1'b0;
            sp_snap12 <= 1'b0;
            sp_snap13 <= 1'b0;
            sp_snap14 <= 1'b0;
            sp_snap15 <= 1'b0;
            sp_snap16 <= 1'b0;
            sp_snap17 <= 1'b0;
            sp_snap18 <= 1'b0;
            sp_snap19 <= 1'b0;
            sp_snap20 <= 1'b0;
            sp_snap21 <= 1'b0;
            sp_snap22 <= 1'b0;
            sp_snap23 <= 1'b0;
            sp_snap24 <= 1'b0;
            sp_snap25 <= 1'b0;
            sp_snap26 <= 1'b0;
            sp_snap27 <= 1'b0;
            sp_snap28 <= 1'b0;
            sp_snap29 <= 1'b0;
            sp_snap30 <= 1'b0;
            sp_snap31 <= 1'b0;
            sp_snap40 <= 1'b0;
            sp_snap41 <= 1'b0;
            sp_snap42 <= 1'b0;
            sp_snap43 <= 1'b0;
            sp_snap44 <= 1'b0;
            sp_snap45 <= 1'b0;
            sp_snap46 <= 1'b0;
            sp_snap47 <= 1'b0;
            sp_snap48 <= 1'b0;
            sp_snap49 <= 1'b0;
            sp_snap50 <= 1'b0;
            sp_snap51 <= 1'b0;
            sp_snap52 <= 1'b0;
            sp_snap53 <= 1'b0;
            sp_snap54 <= 1'b0;
            sp_snap55 <= 1'b0;
            sp_snap56 <= 1'b0;
            sp_snap57 <= 1'b0;
            sp_snap58 <= 1'b0;
            sp_snap59 <= 1'b0;
            sp_snap60 <= 1'b0;
            sp_snap61 <= 1'b0;
            sp_snap62 <= 1'b0;
            sp_snap63 <= 1'b0;
        end else if (sp_ensnap && (code[0] & !code[1] & !code[2])) begin
            sp_snap8 <= capo[8];
            sp_snap9 <= capo[9];
            sp_snap10 <= capo[10];
            sp_snap11 <= capo[11];
            sp_snap12 <= capo[12];
            sp_snap13 <= capo[13];
            sp_snap14 <= capo[14];
            sp_snap15 <= capo[15];
            sp_snap16 <= capo[16];
            sp_snap17 <= capo[17];
            sp_snap18 <= capo[18];
            sp_snap19 <= capo[19];
            sp_snap20 <= capo[20];
            sp_snap21 <= capo[21];
            sp_snap22 <= capo[22];
            sp_snap23 <= capo[23];
            sp_snap24 <= capo[24];
            sp_snap25 <= capo[25];
            sp_snap26 <= capo[26];
            sp_snap27 <= capo[27];
            sp_snap28 <= capo[28];
            sp_snap29 <= capo[29];
            sp_snap30 <= capo[30];
            sp_snap31 <= capo[31];
            sp_snap40 <= capo[40];
            sp_snap41 <= capo[41];
            sp_snap42 <= capo[42];
            sp_snap43 <= capo[43];
            sp_snap44 <= capo[44];
            sp_snap45 <= capo[45];
            sp_snap46 <= capo[46];
            sp_snap47 <= capo[47];
            sp_snap48 <= capo[48];
            sp_snap49 <= capo[49];
            sp_snap50 <= capo[50];
            sp_snap51 <= capo[51];
            sp_snap52 <= capo[52];
            sp_snap53 <= capo[53];
            sp_snap54 <= capo[54];
            sp_snap55 <= capo[55];
            sp_snap56 <= capo[56];
            sp_snap57 <= capo[57];
            sp_snap58 <= capo[58];
            sp_snap59 <= capo[59];
            sp_snap60 <= capo[60];
            sp_snap61 <= capo[61];
            sp_snap62 <= capo[62];
            sp_snap63 <= capo[63];
        end

    reg tog1 = 1'b0, dsd1 = 1'b0, tl1 = 1'b0, il1 = 1'b0, tr1 = 1'b0, ir1 = 1'b0;
    reg sl1 = 1'b0, sr1 = 1'b0, dm1 = 1'b0, runn = 1'b0, runp = 1'b0;
    reg [4:0] yn = 5'd0;
    wire runx = pcm & d5 ? runn : runp;
    wire onx = ~mpdx & runx;
    wire lselx = pcm ? dm1 : code == 3'd2 ? il1 : code == 3'd3 ? tl1 : 1'b1;
    wire rselx = pcm ? dm1 : code == 3'd2 ? ir1 : code == 3'd3 ? tr1 : 1'b1;
    wire [4:0] y = {onx & (pcm ? ~d5 & ~tog1 : dop & ~dsd1), ~mpdx & (~runx | rselx), ~mpdx & (~runx | lselx),
                    onx & (pcm ? sr1 : dop & (code[0] ? ir1 : tr1)), onx & (pcm ? sl1 : dop & (code[0] ? il1 : tl1))};
    wire fwd = ~mpdx & runp & pcm & d5;
    wire dm1d;
    LUT3 #(.INIT(8'h80)) dm1d_lut (.I0(dc[5]), .I1(pcm), .I2(run), .F(dm1d));
    always @(negedge osc_clk or posedge mpdx)
        if (mpdx) begin
            tog1 <= 1'b0;
            dsd1 <= 1'b0;
            tl1 <= 1'b0;
            il1 <= 1'b0;
            tr1 <= 1'b0;
            ir1 <= 1'b0;
            sl1 <= 1'b0;
            sr1 <= 1'b0;
            dm1 <= 1'b0;
            yn <= 5'd0;
        end else begin
            tog1 <= tog;
            dsd1 <= dsdclk;
            tl1 <= tl[0];
            il1 <= il[0];
            tr1 <= tr[0];
            ir1 <= ir[0];
            sl1 <= snl[idx];
            sr1 <= snr[idx];
            dm1 <= dm1d;
            yn <= y;
        end
    always @(negedge osc_clk)
        runn <= run;
    always @(posedge osc_clk)
        runp <= run;

    assign soc_bclk = run & bclk;
    assign soc_lrck = run & sc_m[5];
    wire mclk2, mclk4;
    wire s00 = ~mcm7 & ~mcm8 & ~code1;
    (* BEL = "X1Y9/LUT1" *) LUT4 #(.INIT(16'h0008)) mclk2_lut (.I0(h1), .I1(mcm7), .I2(mcm8), .I3(code1), .F(mclk2));
    (* BEL = "X1Y9/LUT2" *) LUT4 #(.INIT(16'h0400)) mclk4_lut (.I0(mcm7), .I1(mcm8), .I2(code1), .I3(h0[1]), .F(mclk4));
    (* BEL = "X1Y9/LUT0" *) LUT4 #(.INIT(16'hFFEC)) mclk_lut (.I0(osc), .I1(mclk2), .I2(s00), .I3(mclk4), .F(dac_mclk));
    ODDRC dac_l_data_o (.D0(yn[0]), .D1(y[0]), .CLEAR(mpdx), .TX(1'b0), .CLK(osc_clk), .Q0(dac_l_data), .Q1());
    ODDRC dac_r_data_o (.D0(yn[1]), .D1(y[1]), .CLEAR(mpdx), .TX(1'b0), .CLK(osc_clk), .Q0(dac_r_data), .Q1());
    ODDRC dac_l_lrck_o (.D0(yn[2]), .D1(y[2]), .CLEAR(mpdx), .TX(1'b0), .CLK(osc_clk), .Q0(dac_l_lrck), .Q1());
    ODDRC dac_r_lrck_o (.D0(yn[3]), .D1(y[3]), .CLEAR(mpdx), .TX(1'b0), .CLK(osc_clk), .Q0(dac_r_lrck), .Q1());
    ODDRC dac_sclk_o (.D0(yn[4] | fwd), .D1(y[4]), .CLEAR(mpdx), .TX(1'b0), .CLK(osc_clk), .Q0(dac_sclk), .Q1());
    assign spdif = sp_spout;

    IOBUF osc_a_en_io (.O(), .IO(osc_a_en), .I(~mpd & ~xpd1), .OEN(1'b0));
    IOBUF osc_b_en_io (.O(), .IO(osc_b_en), .I(~mpd & ~xpd2), .OEN(1'b0));
    assign {g0_9, g0_8, g0_6, g0_5, g0_4, g0_3, g0_2, g0_1, g0_0} = {gpo0[9:8], gpo0[6:0]};
    IOBUF g0_7_io (.O(), .IO(g0_7), .I(gpo0[7]), .OEN(1'b0));
    assign {g1_9, g1_8, g1_7, g1_0} = {gpo1[9:7], gpo1[0]};
    IOBUF g1_1_io (.O(), .IO(g1_1), .I(gpo1[1]), .OEN(1'b0));
    IOBUF g1_2_io (.O(), .IO(g1_2), .I(gpo1[2]), .OEN(1'b0));
    IOBUF g1_3_io (.O(), .IO(g1_3), .I(gpo1[3]), .OEN(1'b0));
    IOBUF g1_4_io (.O(), .IO(g1_4), .I(gpo1[4]), .OEN(1'b0));
    IOBUF g1_5_io (.O(), .IO(g1_5), .I(gpo1[5]), .OEN(1'b0));
    IOBUF g1_6_io (.O(), .IO(g1_6), .I(gpo1[6]), .OEN(1'b0));
endmodule
