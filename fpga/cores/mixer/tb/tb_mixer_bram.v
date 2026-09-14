// ============================================================
//  tb_mixer_bram.v -- co-sim for hx_mixer_bram.v against mixer_render
//
//  HX-421's tb_mix_seq method, retargeted: replay a golden scene (the real
//  mixer_render output) through the engine with a read port answered LATENCY
//  cycles late, and require bit-identical output frames. N/CHW are
//  parameters (override with iverilog -P), the vector file is +VEC=..., the
//  latency +LAT=... . Also checks the pos RAM export against the state RAM.
//
//  Public domain (CC0). No warranty.
// ============================================================

`timescale 1ns/1ps
`default_nettype none

module tb_mixer_bram;
    parameter integer N = 16;
    parameter integer CHW = 4;
    localparam integer STRIDE = 1024;

    reg          clk = 0, rst;
    reg          cfg_we;
    reg  [CHW-1:0] cfg_ch;
    reg  [2:0]   cfg_field;
    reg  [31:0]  cfg_data;
    reg  [3:0]   headroom, out_shift;
    reg  signed [31:0] out_offset, out_min, out_max;
    reg          start, render;

    wire         rd_req;
    wire [CHW-1:0] rd_ch;
    wire [31:0]  rd_addr;
    reg          rd_ack;
    reg  signed [15:0] rd_data;
    wire signed [31:0] out_l, out_r;
    wire         out_valid, busy;
    reg  [CHW-1:0] pos_sel;
    wire [23:0]  pos_out;

    reg signed [15:0] src [0:N*STRIDE-1];

    hx_mixer_bram #(.N(N), .CHW(CHW)) dut (
        .clk(clk), .rst(rst),
        .cfg_we(cfg_we), .cfg_ch(cfg_ch), .cfg_field(cfg_field), .cfg_data(cfg_data),
        .ch_mute({N{1'b0}}),
        .headroom_bits(headroom), .out_shift(out_shift), .out_offset(out_offset),
        .out_min(out_min), .out_max(out_max),
        .start(start), .render(render),
        .rd_req(rd_req), .rd_ch(rd_ch), .rd_addr(rd_addr), .rd_ack(rd_ack), .rd_data(rd_data),
        .out_l(out_l), .out_r(out_r), .out_valid(out_valid), .busy(busy),
        .pos_sel(pos_sel), .pos_out(pos_out)
    );

    always #5 clk = ~clk;

    // ---- read-port latency model ----
    integer LATENCY;
    reg        pend;
    integer    lat;
    reg [31:0] hold_idx;
    always @(posedge clk) begin
        rd_ack <= 1'b0;
        if (rst) begin pend <= 0; end
        else if (rd_req && !pend) begin
            pend <= 1; lat <= LATENCY;
            hold_idx <= rd_ch*STRIDE + rd_addr;
        end else if (pend) begin
            if (lat <= 0) begin
                rd_ack  <= 1'b1;
                rd_data <= (hold_idx < N*STRIDE) ? src[hold_idx] : 16'sd0;
                pend    <= 0;
            end else lat <= lat - 1;
        end
    end

    integer fd, r, i, k, hr, sh, nn, nout, stride, fails, cyc, worst_cyc, pos_fails, pc;
    integer ci, ccu, cac, cmu, clp, cll, sci, snsrc;
    reg [31:0] shi, slo, offh, minh, maxh;
    reg [15:0] cvol, cpl, cpr, sv;
    reg [15:0] exp_l [0:1023];
    reg [15:0] exp_r [0:1023];
    reg [127:0] tok;
    reg [1023:0] vecfile;

    task cfgw(input [CHW-1:0] ch, input [2:0] fld, input [31:0] d);
        begin cfg_ch=ch; cfg_field=fld; cfg_data=d; cfg_we=1; @(posedge clk); #1; cfg_we=0; end
    endtask

    initial begin
        if (!$value$plusargs("LAT=%d", LATENCY)) LATENCY = 7;
        if (!$value$plusargs("VEC=%s", vecfile)) vecfile = "mix16_vectors.txt";

        fd = $fopen(vecfile, "r");
        if (fd==0) begin $display("FATAL: cannot open vector file"); $finish; end

        rst=1; cfg_we=0; start=0; render=0; pos_sel=0;
        @(posedge clk); #1; @(posedge clk); #1; rst=0;

        r = $fscanf(fd, "HDR %d %d %h %h %h %d %d %d\n", hr, sh, offh, minh, maxh, nn, nout, stride);
        if (nn != N) begin $display("FATAL: vectors are for %0d channels, DUT has %0d", nn, N); $finish; end
        headroom=hr[3:0]; out_shift=sh[3:0]; out_offset=offh; out_min=minh; out_max=maxh;

        // write every parameter before the flags that activate the channel
        for (i=0;i<nn;i=i+1) begin
            r = $fscanf(fd, "CH %d %d %d %d %d %d %h %h %h %h %h\n",
                        ci, ccu, cac, cmu, clp, cll, shi, slo, cvol, cpl, cpr);
            cfgw(ci[CHW-1:0], 3'd0, slo);
            cfgw(ci[CHW-1:0], 3'd1, shi);
            cfgw(ci[CHW-1:0], 3'd3, {16'd0, cvol});
            cfgw(ci[CHW-1:0], 3'd4, {16'd0, cpl});
            cfgw(ci[CHW-1:0], 3'd5, {16'd0, cpr});
            cfgw(ci[CHW-1:0], 3'd6, cll[31:0]);
            cfgw(ci[CHW-1:0], 3'd2, {28'd0, clp[0], cmu[0], cac[0], ccu[0]});
        end
        for (i=0;i<nn;i=i+1) begin
            r = $fscanf(fd, "SRC %d %d\n", sci, snsrc);
            for (k=0;k<snsrc;k=k+1) begin r=$fscanf(fd,"%h\n",sv); src[sci*STRIDE+k]=sv; end
        end
        r = $fscanf(fd, "%s\n", tok);
        for (i=0;i<nout;i=i+1) r = $fscanf(fd, "%h %h\n", exp_l[i], exp_r[i]);
        $fclose(fd);

        start=1; @(posedge clk); #1; start=0;
        @(posedge clk); wait (busy==1'b0); #1;

        fails = 0; worst_cyc = 0;
        for (k=0;k<nout;k=k+1) begin
            render=1; cyc=0; @(posedge clk); #1; render=0;
            while (out_valid !== 1'b1) begin @(posedge clk); #1; cyc=cyc+1; end
            if (cyc > worst_cyc) worst_cyc = cyc;
            if (out_l[15:0] !== exp_l[k] || out_r[15:0] !== exp_r[k]) begin
                fails = fails + 1;
                if (fails <= 20)
                    $display("MISMATCH frame %0d: dut(%0d,%0d) exp(%0d,%0d)",
                             k, $signed(out_l[15:0]), $signed(out_r[15:0]),
                             $signed(exp_l[k]), $signed(exp_r[k]));
            end
            @(posedge clk); wait (busy==1'b0); #1;
        end

        // pos RAM export (registered: valid one cycle after pos_sel) must match
        // the src_pos word in the state RAM
        pos_fails = 0;
        for (pc=0; pc<N; pc=pc+1) begin
            pos_sel = pc[CHW-1:0]; @(posedge clk); #1;
            if (pos_out !== dut.st_ram[pc*4+1][23:0]) begin
                $display("POSFAIL ch %0d: pos_out=%0d state src_pos=%0d", pc, pos_out, dut.st_ram[pc*4+1][23:0]);
                pos_fails = pos_fails + 1;
            end
        end

        $display("hx_mixer_bram co-sim (N=%0d, latency=%0d): %0d frames, %0d mismatches, worst %0d cyc/frame (of 2177 @96MHz/44.1kHz); pos export %0d mismatches",
                 N, LATENCY, nout, fails, worst_cyc, pos_fails);
        if (fails==0 && pos_fails==0) $display("RESULT: PASS");
        else                          $display("RESULT: FAIL");
        $finish;
    end
endmodule

`default_nettype wire
