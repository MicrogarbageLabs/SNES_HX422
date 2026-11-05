`timescale 1 ns / 100 ps
// hx_mix_tb.v -- co-simulation of hx_mix.v against ref/mix_ref.c (G2).
//
//   mix_ref scene <n> <dir>  makes <dir>/sram.hex, cmds.txt, expected.txt
//   vvp hx_mix_sim +dir=<dir> +frames=<n> [+stopfail]   (+stopfail: end at the first miss)
//
// The mixer reads its samples through the real second-bus controller
// (hx_sram2.v) from the timing-enforcing SRAM model, so a fetch that the
// arbiter or the access timing got wrong shows up as a wrong output, not as
// a pass. Each frame: the scene's register writes for that frame (made while
// the mixer is between passes, as mix_ref.c assumes), one tick, wait for the
// pass, then compare both channels with the model's.
//
// Command lines: "f W aa dd" a register write at $3C90+aa; "f C src dst len"
// a block copy inside the SRAM, which is what the SD DMA does for a stream
// refill; "f M lane wr" a write index published through the MCU (SPI) port;
// "f A aaaa dd" a write at any address (the handle page, rev 0.41), after
// which the bench waits for the play machine as the 65816 effectively does;
// "f B aaaa dd" the same without the wait (rev 0.50: a steer racing a play).
// Every frame's writes end with that wait too, before the tick.
// The last line of expected.txt, "X u0 u1 rd0 rd1 ph act drop last", is each
// lane's underrun count and read index at the end, voice 0's past-head bit,
// the active mask, the handles' dropped count and last play's voice, and the
// last steer's result (rev 0.50).
module hx_mix_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  reg         tick = 0;
  wire        mix_en;
  wire signed [15:0] out_l, out_r;
  wire        mx_req, mx_ack, mx_we;
  wire [7:0]  mx_wdata;
  wire [18:0] mx_addr;
  wire [7:0]  mx_rdata;
  wire        m_hit, s_hit, w_hit;
  wire [7:0]  m_dout, s_dout;
  wire [18:0] ram_addr;
  wire [7:0]  ram_dout, dq;
  reg         mcu_we = 0, mcu_lane = 0;
  reg  [19:0] mcu_val = 20'd0;
  wire [19:0] rd0, rd1;
  wire        ram_drive, ram_we_n, ram_oe_n;

  always #5.208 clk = ~clk;          // ~96 MHz

`ifndef CTL_HEX
`define CTL_HEX "../hx_mctl_ucode.hex"
`endif
  hx_mix #(.ROM_FILE("../hx_mix_rom.hex"), .EXP_FILE("../hx_mix_exp.hex"), .FX_FILE("../hx_fx_ucode.hex"), .CTL_FILE(`CTL_HEX)) dut (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(m_hit), .dout(m_dout), .tick(tick), .mix_en(mix_en),
    .out_l(out_l), .out_r(out_r),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(mx_we), .mx_wdata(mx_wdata),
    .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .mcu_wr_we(mcu_we), .mcu_wr_lane(mcu_lane), .mcu_wr_val(mcu_val),
    .rd0(rd0), .rd1(rd1));

  hx_sram2 bus (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(s_hit), .dout(s_dout),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(mx_we), .mx_wdata(mx_wdata),
    .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .mv_req(1'b0), .mv_addr(19'd0), .mv_data(8'd0), .mv_ack(),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(1'b0), .ae_addr(19'd0), .ae_ack(), .ae_rdata(),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask

  reg [1023:0] dir;
  integer frames, f, fails, cf, ef, cfr, cra, cdat, efr, el, er, rc, maxlen;

  // waits with a limit: a broken engine or pass that never finishes is a
  // failure, not a hang (rev 0.54)
  integer wn;
  task wait_ctl;
    begin
      wn = 0;
      while (dut.ctl_busy) begin
        @(negedge clk); wn = wn + 1;
        if (wn > 200000) begin $display("FAIL the control engine never went idle (frame %0d)", f); $finish; end
      end
    end
  endtask
  task wait_pass;
    begin
      wn = 0;
      while (dut.st != 0) begin
        @(negedge clk); wn = wn + 1;
        if (wn > 200000) begin $display("FAIL a pass never ended (frame %0d)", f); $finish; end
      end
    end
  endtask
  integer csrc, cdst, clen, k, xu0, xu1, xr0, xr1, xph, xact, xdrop, xlast, xsteer;
  integer fxclk = 0, fxmax = 0;            // the effects' share of a pass (rev 0.49)
  always @(posedge clk) begin
    if (dut.st == 7'd65) fxclk = fxclk + 1;
    if (tick) fxclk = 0;
    if (fxclk > fxmax) fxmax = fxclk;
  end
  reg [7:0] ctype;
  reg pending;
  reg [7:0] hexbyte [0:131071];

  initial begin
    if (!$value$plusargs("dir=%s", dir)) dir = "mix_s2";
    if (!$value$plusargs("frames=%d", frames)) frames = 420;
    fails = 0; maxlen = 0;
    $readmemh({dir, "/sram.hex"}, hexbyte);
    for (f = 0; f < 131072; f = f + 1) mem.mem[f] = hexbyte[f];
    cf = $fopen({dir, "/cmds.txt"}, "r");
    ef = $fopen({dir, "/expected.txt"}, "r");
    if (cf == 0 || ef == 0) begin $display("FAIL cannot open the scene in %0s", dir); $finish; end

    repeat (4) @(negedge clk);
    wr(24'h003C72, 8'd6);             // the model's floor; the cart runs at 5

    rc = $fscanf(cf, "%d %c", cfr, ctype);
    pending = (rc == 2);
    for (f = 0; f < frames; f = f + 1) begin
      while (pending && cfr == f) begin
        if (ctype == "W") begin
          rc = $fscanf(cf, " %h %h\n", cra, cdat);
          wr(24'h003C90 + cra, cdat[7:0]);
        end else if (ctype == "A") begin       // any address: the handle page (rev 0.41)
          rc = $fscanf(cf, " %h %h\n", cra, cdat);
          wr(cra[23:0], cdat[7:0]);
          wait_ctl;                              // the 65816 waits for the play machine
        end else if (ctype == "B") begin       // the same, without the wait (rev 0.50)
          rc = $fscanf(cf, " %h %h\n", cra, cdat);
          wr(cra[23:0], cdat[7:0]);
        end else if (ctype == "C") begin       // the SD DMA refilling a ring
          rc = $fscanf(cf, " %h %h %h\n", csrc, cdst, clen);
          for (k = 0; k < clen; k = k + 1) mem.mem[cdst + k] = mem.mem[csrc + k];
        end else begin                          // "M": the ARM publishes over SPI
          rc = $fscanf(cf, " %h %h\n", cra, cdat);
          @(negedge clk); mcu_lane = cra[0]; mcu_val = cdat[19:0]; mcu_we = 1;
          @(negedge clk); mcu_we = 0;
        end
        rc = $fscanf(cf, "%d %c", cfr, ctype);
        pending = (rc == 2);
      end
      wait_ctl;
      @(negedge clk); tick = 1;
      @(negedge clk); tick = 0;
      wait_pass;
      rc = $fscanf(ef, "%d %h %h\n", efr, el, er);
      if (out_l !== el[15:0] || out_r !== er[15:0]) begin
        if (fails < 8) $display("FAIL frame %0d: got %h %h want %h %h", f, out_l, out_r, el[15:0], er[15:0]);
        fails = fails + 1;
        if ($test$plusargs("stopfail")) begin $display("FAIL hx_mix: stopped at the first miss"); $finish; end
      end
      if (dut.pass_len > maxlen) maxlen = dut.pass_len;
      repeat (16) @(negedge clk);
    end

    rc = $fscanf(ef, "X %h %h %h %h %h %h %h %h %h\n", xu0, xu1, xr0, xr1, xph, xact, xdrop, xlast, xsteer);
    if (rc == 9) begin
      if (dut.s_last !== xsteer[7:0]) begin
        $display("FAIL the last steer %h want %h", dut.s_last, xsteer[7:0]); fails = fails + 1;
      end
      if (dut.dropped !== xdrop[7:0] || dut.tg_last !== xlast[7:0]) begin
        $display("FAIL handles: dropped %h last %h want %h %h", dut.dropped, dut.tg_last, xdrop[7:0], xlast[7:0]);
        fails = fails + 1;
      end
      if (dut.active !== xact[15:0]) begin
        $display("FAIL active mask %h want %h", dut.active, xact[15:0]); fails = fails + 1;
      end
      if (dut.vram[8][16] !== xph[0]) begin
        $display("FAIL voice 0 past-head bit %b want %b", dut.vram[8][16], xph[0]); fails = fails + 1;
      end
      if (dut.und0 !== xu0[7:0] || dut.und1 !== xu1[7:0]) begin
        $display("FAIL underruns %h %h want %h %h", dut.und0, dut.und1, xu0[7:0], xu1[7:0]); fails = fails + 1;
      end
      if (rd0 !== xr0[19:0] || rd1 !== xr1[19:0]) begin
        $display("FAIL read index %h %h want %h %h", rd0, rd1, xr0[19:0], xr1[19:0]); fails = fails + 1;
      end
    end else begin
      $display("FAIL expected.txt has no X line"); fails = fails + 1;
    end
    if (mem.violations != 0) begin $display("FAIL %0d SRAM timing violations", mem.violations); fails = fails + 1; end
    if (dut.overruns != 0)   begin $display("FAIL %0d overruns", dut.overruns); fails = fails + 1; end
    if (fails == 0) $display("PASS hx_mix: %0d frames bit-exact to mix_ref.c, longest pass %0d of 2048 clocks (effects %0d)", frames, maxlen, fxmax);
    else            $display("FAIL hx_mix: %0d", fails);
    $finish;
  end
  // the control engine's envelope job: its longest, from the pass's last voice (rev 0.53)
  integer ejc = 0, ejmax = 0;
  always @(posedge clk) begin
    if (dut.env_req) ejc = ejc + 1;
    else begin if (ejc > ejmax) ejmax = ejc; ejc = 0; end
  end
  final $display("envelope job: longest %0d clocks", ejmax);
endmodule
