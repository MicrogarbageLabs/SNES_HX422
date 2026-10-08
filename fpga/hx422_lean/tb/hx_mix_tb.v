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
  wire        ram_drive, ram_we_n, ram_oe_n;

  always #5.208 clk = ~clk;          // ~96 MHz

  hx_mix #(.ROM_FILE("../hx_mix_rom.hex")) dut (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(m_hit), .dout(m_dout), .tick(tick), .mix_en(mix_en),
    .out_l(out_l), .out_r(out_r),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata));

  hx_sram2 bus (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .snes_write_n(1'b1), .snes_cpu_clk(1'b0),
    .win_hit(w_hit), .reg_hit(s_hit), .dout(s_dout),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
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

    rc = $fscanf(cf, "%d %h %h\n", cfr, cra, cdat);
    pending = (rc == 3);
    for (f = 0; f < frames; f = f + 1) begin
      while (pending && cfr == f) begin
        wr(24'h003C90 + cra, cdat[7:0]);
        rc = $fscanf(cf, "%d %h %h\n", cfr, cra, cdat);
        pending = (rc == 3);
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

    if (mem.violations != 0) begin $display("FAIL %0d SRAM timing violations", mem.violations); fails = fails + 1; end
    if (dut.overruns != 0)   begin $display("FAIL %0d overruns", dut.overruns); fails = fails + 1; end
    if (fails == 0) $display("PASS hx_mix: %0d frames bit-exact to mix_ref.c, longest pass %0d of 2048 clocks", frames, maxlen);
    else            $display("FAIL hx_mix: %0d", fails);
    $finish;
  end
endmodule
