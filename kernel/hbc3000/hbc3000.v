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

    reg xsel = 1'b0, cm8 = 1'b0, cm7 = 1'b0, d5 = 1'b0, d4 = 1'b0, d2or4 = 1'b0;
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
    always @(negedge bclk48)
        if (run && sc_m == 6'd2)
            cap <= m;

    wire pcm = code == 3'd0;
    wire dop = code[1] & ~code[2];
    wire pcmrun = run & pcm;
    wire dsdrun = run & (dop | code == 3'd4);

    wire pcmclk = ~pcmrun | bclk;
    reg [5:0] dc_m = 6'd0, dc_s = 6'd0;
    always @(posedge pcmclk or negedge pcmrun)
        if (!pcmrun)
            dc_m <= 6'd0;
        else
            dc_m <= dc_s + 6'd1;
    always @(negedge pcmclk or negedge pcmrun)
        if (!pcmrun)
            dc_s <= 6'd0;
        else
            dc_s <= dc_m;
    reg [31:0] snl = 32'd0, snr = 32'd0;
    reg [4:0] idx = 5'd0;
    always @(posedge pcmclk)
        if (pcmrun) begin
            idx <= dc_s[4:0];
            if (dc_s == 6'd0) begin
                snl <= rev32(cap[63:32]);
                snr <= rev32(cap[31:0]);
            end
        end

    wire fall_b = d5 | (tog & cnt == n);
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
    wire [7:0] mk = cap[63:56];
    reg [7:0] mk_last = 8'd0;
    always @(negedge osc_clk)
        if (!dsdrun)
            mk_last <= 8'd0;
        else if (en_dsd && dl)
            mk_last <= mk;
    wire mk_ok = !MARKER_CHECK || (mk == cap[31:24] && (mk == 8'h05 || mk == 8'hfa) && mk != mk_last);
    wire [15:0] lp = mk_ok ? rev16(cap[55:40]) : 16'h9696;
    wire [15:0] rp = mk_ok ? rev16(cap[23:8]) : 16'h9696;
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
    always @(negedge osc_clk)
        if (dsdrun && en_dsd) begin
            if (dl) begin
                trq <= rp ^ 16'h9696;
                irq <= ~rp ^ 16'h9696;
            end else begin
                trq <= {1'b0, tr[15:1]} ^ 16'h9696;
                irq <= {1'b0, ir[15:1]} ^ 16'h9696;
            end
        end

    wire code1 = code == 3'd1;
    reg h1 = 1'b0;
    reg [1:0] h0 = 2'd0;
    always @(posedge osc_clk) begin
        h1 <= (cm7 & ~cm8 & ~code1) ? ~h1 : 1'b0;
        h0 <= (~cm7 & cm8 & ~code1) ? h0 + 2'd1 : 2'd0;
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
            sp_snap8 <= cap[8];
            sp_snap9 <= cap[9];
            sp_snap10 <= cap[10];
            sp_snap11 <= cap[11];
            sp_snap12 <= cap[12];
            sp_snap13 <= cap[13];
            sp_snap14 <= cap[14];
            sp_snap15 <= cap[15];
            sp_snap16 <= cap[16];
            sp_snap17 <= cap[17];
            sp_snap18 <= cap[18];
            sp_snap19 <= cap[19];
            sp_snap20 <= cap[20];
            sp_snap21 <= cap[21];
            sp_snap22 <= cap[22];
            sp_snap23 <= cap[23];
            sp_snap24 <= cap[24];
            sp_snap25 <= cap[25];
            sp_snap26 <= cap[26];
            sp_snap27 <= cap[27];
            sp_snap28 <= cap[28];
            sp_snap29 <= cap[29];
            sp_snap30 <= cap[30];
            sp_snap31 <= cap[31];
            sp_snap40 <= cap[40];
            sp_snap41 <= cap[41];
            sp_snap42 <= cap[42];
            sp_snap43 <= cap[43];
            sp_snap44 <= cap[44];
            sp_snap45 <= cap[45];
            sp_snap46 <= cap[46];
            sp_snap47 <= cap[47];
            sp_snap48 <= cap[48];
            sp_snap49 <= cap[49];
            sp_snap50 <= cap[50];
            sp_snap51 <= cap[51];
            sp_snap52 <= cap[52];
            sp_snap53 <= cap[53];
            sp_snap54 <= cap[54];
            sp_snap55 <= cap[55];
            sp_snap56 <= cap[56];
            sp_snap57 <= cap[57];
            sp_snap58 <= cap[58];
            sp_snap59 <= cap[59];
            sp_snap60 <= cap[60];
            sp_snap61 <= cap[61];
            sp_snap62 <= cap[62];
            sp_snap63 <= cap[63];
        end

    wire on = ~mpd & run;
    wire lsel = pcm ? dc_m[5] : code == 3'd2 ? il[0] : code == 3'd3 ? tl[0] : 1'b1;
    wire rsel = pcm ? dc_m[5] : code == 3'd2 ? ir[0] : code == 3'd3 ? tr[0] : 1'b1;

    assign soc_bclk = run & bclk;
    assign soc_lrck = run & sc_m[5];
    assign dac_mclk = ~code1 & (cm8 ? (~cm7 & h0[1]) : (cm7 ? h1 : osc));
    assign dac_sclk = on & (pcm ? ~bclk : dop & ~dsdclk);
    assign dac_l_data = on & (pcm ? snl[idx] : dop & (code[0] ? il[0] : tl[0]));
    assign dac_r_data = on & (pcm ? snr[idx] : dop & (code[0] ? ir[0] : tr[0]));
    assign dac_l_lrck = ~mpd & (~run | lsel);
    assign dac_r_lrck = ~mpd & (~run | rsel);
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
