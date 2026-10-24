`timescale 1 ns / 100 ps
// hx_mix_tb.v -- co-simulation of hx_mix.v against ref/mix_ref.c (G2).
//
//   mix_ref scene <n> <dir>  makes <dir>/sram.hex, cmds.txt, expected.txt
//   vvp hx_mix_sim +dir=<dir> +frames=<n>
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
// refill; "f M lane wr" a write index published through the MCU (SPI) port.
// The last line of expected.txt, "X u0 u1 rd0 rd1 ph u2 act", is each lane's
// underrun count and read index at the end, voice 0's past-head bit, the
// own-guard underruns (rev 0.40), the active mask, and the handles' dropped
// count, the voices still fed, the last play's voice and the bytes the last
// feed pass moved (rev 0.41-0.42).
module hx_mix_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  reg         tick = 0;
  wire        mix_en;
  wire signed [15:0] out_l, out_r;
  wire        mx_req, mx_ack;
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

  // the feeder's mover (rev 0.42): a stand-in that copies from the scene's
  // PSRAM image (psram.hex, $400000 up) into the SRAM model, a byte every
  // 8 clocks; hx_mover.v has its own bench
  wire        j_go;
  wire [23:0] j_src;
  wire [18:0] j_dst;
  wire [15:0] j_len;
  reg         mv_busy = 0;
  reg   [7:0] psram [0:65535];
  integer     mj;
  always @(posedge clk) if (j_go && !mv_busy) begin
    mv_busy <= 1;
    fork : copy
      begin
        for (mj = 0; mj < j_len; mj = mj + 1) begin
          repeat (8) @(posedge clk);
          mem.mem[(j_dst + mj) & 19'h7FFFF] = psram[(j_src - 24'h400000 + mj) & 16'hFFFF];
        end
        @(posedge clk) mv_busy <= 0;
      end
    join_none
  end

  hx_mix #(.ROM_FILE("../hx_mix_rom.hex")) dut (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(m_hit), .dout(m_dout), .tick(tick), .mix_en(mix_en),
    .out_l(out_l), .out_r(out_r),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .j_go(j_go), .j_src(j_src), .j_dst(j_dst), .j_len(j_len), .mv_busy(mv_busy),
    .mcu_wr_we(mcu_we), .mcu_wr_lane(mcu_lane), .mcu_wr_val(mcu_val),
    .rd0(rd0), .rd1(rd1));

  hx_sram2 bus (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(s_hit), .dout(s_dout),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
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
  integer csrc, cdst, clen, k, xu0, xu1, xr0, xr1, xph, xu2, xact, xdrop, xfon, xlast, xfed, xsum;
  integer fed_sum = 0;
  reg [7:0] ctype;
  reg pending;
  reg [7:0] hexbyte [0:131071];

  initial begin
    if (!$value$plusargs("dir=%s", dir)) dir = "mix_s2";
    if (!$value$plusargs("frames=%d", frames)) frames = 420;
    fails = 0; maxlen = 0;
    $readmemh({dir, "/sram.hex"}, hexbyte);
    $readmemh({dir, "/psram.hex"}, psram);       // the feeder's sources (rev 0.42)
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
          while (dut.tst != 0 || dut.fst != 0) @(negedge clk);   // the 65816 waits for both machines
          if (cra[23:0] == 24'h003C64)        // the pass's hash: its bytes, and who is still fed
            fed_sum = ({fed_sum[14:0], fed_sum[15]} + dut.fed_last + dut.fon) & 16'hFFFF;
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
      @(negedge clk); tick = 1;
      @(negedge clk); tick = 0;
      while (dut.st != 0) @(negedge clk);
      rc = $fscanf(ef, "%d %h %h\n", efr, el, er);
      if (out_l !== el[15:0] || out_r !== er[15:0]) begin
        if (fails < 8) $display("FAIL frame %0d: got %h %h want %h %h", f, out_l, out_r, el[15:0], er[15:0]);
        fails = fails + 1;
      end
      if (dut.pass_len > maxlen) maxlen = dut.pass_len;
      repeat (16) @(negedge clk);
    end

    rc = $fscanf(ef, "X %h %h %h %h %h %h %h %h %h %h %h %h\n", xu0, xu1, xr0, xr1, xph, xu2, xact, xdrop, xfon, xlast, xfed, xsum);
    if (rc == 12) begin
      if (dut.dropped !== xdrop[7:0] || dut.fon !== xfon[15:0] || dut.tg_last !== xlast[7:0]
          || dut.fed_last !== xfed[15:0] || fed_sum[15:0] !== xsum[15:0]) begin
        $display("FAIL handles: dropped %h feeding %h last %h fed %h total %h want %h %h %h %h %h",
                 dut.dropped, dut.fon, dut.tg_last, dut.fed_last, fed_sum[15:0],
                 xdrop[7:0], xfon[15:0], xlast[7:0], xfed[15:0], xsum[15:0]);
        fails = fails + 1;
      end
      if (dut.und2 !== xu2[7:0]) begin
        $display("FAIL own-guard underruns %h want %h", dut.und2, xu2[7:0]); fails = fails + 1;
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
    if (fails == 0) $display("PASS hx_mix: %0d frames bit-exact to mix_ref.c, longest pass %0d of 2048 clocks", frames, maxlen);
    else            $display("FAIL hx_mix: %0d", fails);
    $finish;
  end
endmodule
