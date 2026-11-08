`timescale 1 ns / 1 ns
// hx_3d_gen_tb.v -- the 3D core's step 2: hx_3d_if with its record generator (hx_3d_gen.v),
// writing through the real second-bus arbiter (hx_sram2.v) into a timed SRAM, with the mixer
// and the mover competing for the bus. Against emu/r3d_pattern.h, byte for byte.
//   gcc -o gen_expect gen_expect.c && ./gen_expect 5 > gen_expect.hex
//   iverilog -g2012 -o hx_3d_gen_sim hx_3d_gen_tb.v ../hx_3d_if.v ../hx_3d_gen.v ../hx_3d_rast.v ../hx_sram2.v sram_model.v
//   vvp -n hx_3d_gen_sim
//
// A 3-slot ring at $28000: the generator fills it (frames 0-2) and must stop; the player then
// reports 2 frames used, and frames 3 and 4 must replace slots 0 and 1 and leave slot 2 alone.
// Every byte of every record checked, the slots' tails (past 34,816) untouched, the mailbox
// answered by the core while it delivers and by nothing when it doesn't.
module hx_3d_gen_tb;
  localparam BASE = 24'h028000, SLOT = 38400, REC = 34816;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  wire        hit, mb_ovr;
  wire [7:0]  dout;
  wire        b2_req, b2_ack;
  wire [18:0] b2_addr;
  wire [7:0]  b2_wdata;
  integer     fails = 0, checks = 0, i, f, s, t;
  reg  [7:0]  expect_ [0:5 * REC - 1];

  always #5 clk = ~clk;

  hx_3d_if dut (.clk(clk), .addr_q(addr), .addr_lo(addr[10:0]), .wr_end(wr_end), .din(din),
                .hit(hit), .dout(dout), .mb_ovr(mb_ovr),
                .b2_req(b2_req), .b2_we(), .b2_addr(b2_addr), .b2_wdata(b2_wdata), .b2_ack(b2_ack), .b2_rdata(8'd0));

  // ---- the second bus: the real arbiter, a timed SRAM, the mixer and the mover asking at random ----
  reg         mx_req = 0, mv_req = 0;
  reg  [18:0] mx_addr = 19'd0, mv_addr = 19'd0;
  reg   [7:0] mv_data = 8'd0;
  wire        mx_ack, mv_ack;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;

  hx_sram2 bus (.clk(clk), .addr_q(24'h000000), .wr_end(1'b0), .din(8'h00),
    .reg_hit(), .dout(),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(1'b0), .mx_wdata(8'd0), .mx_ack(mx_ack), .mx_rdata(),
    .mv_req(mv_req), .mv_addr(mv_addr), .mv_data(mv_data), .mv_ack(mv_ack),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(b2_req), .ae_addr(b2_addr), .ae_ack(b2_ack), .ae_rdata(), .ae_we(1'b1), .ae_wdata(b2_wdata),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  reg [15:0] rc = 16'h1234;
  always @(posedge clk) begin
    rc <= rc * 16'd25173 + 16'd13849;
    if (mx_ack) mx_req <= 1'b0;
    else if (~mx_req && rc[9:7] == 3'd3) begin mx_req <= 1'b1; mx_addr <= {rc[14:0], 4'd0}; end
    // the mover writes back the byte already there, away from the ring: real traffic, no change
    if (mv_ack) mv_req <= 1'b0;
    else if (~mv_req && rc[12:10] == 3'd5) begin
      mv_req  <= 1'b1;
      mv_addr <= {4'b0001, rc[14:0]};
      mv_data <= mem.mem[{4'b0001, rc[14:0]}];
    end
  end

  task check(input [7:0] got, input [7:0] want, input [255:0] what, input integer at);
    begin
      checks = checks + 1;
      if (got !== want) begin
        fails = fails + 1;
        if (fails < 20) $display("  %0s at %0d: got %02x, want %02x", what, at, got, want);
      end
    end
  endtask

  task write(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk) addr = a; din = d; wr_end = 1;
      @(negedge clk) wr_end = 0; addr = 24'h000000;
    end
  endtask

  task read(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk) addr = a;
      @(negedge clk); @(negedge clk);
      d = dout;
      addr = 24'h000000;
    end
  endtask

  reg [7:0] lo, hi, d;
  task written(output [15:0] w);                 // as the player reads it: two equal reads
    reg [15:0] w1, w2;
    begin
      w2 = 16'hFFFF;
      forever begin
        read(24'h002BCC, lo); read(24'h002BCD, hi); w1 = {hi, lo};
        if (w1 == w2) break;
        w2 = w1;
      end
      w = w1;
    end
  endtask

  task slot_is(input integer sl, input integer fr);
    begin
      for (i = 0; i < REC; i = i + 1) check(mem.mem[BASE - 24'h020000 * 0 + sl * SLOT + i], expect_[fr * REC + i], "record byte", i);
      for (i = REC; i < SLOT; i = i + 997) check(mem.mem[BASE + sl * SLOT + i], 8'hA5, "slot tail untouched", i);
    end
  endtask

  reg [15:0] w;
  initial begin
    $readmemh("gen_expect.hex", expect_);
    for (i = BASE; i < BASE + 3 * SLOT + 64; i = i + 1) mem.mem[i] = 8'hA5;

    // off: nothing answers the mailbox, nothing is written
    addr = 24'h002BCC; #1; checks = checks + 1; if (hit || mb_ovr) begin fails = fails + 1; $display("  the mailbox answered while off"); end

    // the ring and on: base $28000, 3 slots, the player's count 0, delivery on with the pattern
    write(24'h003CFB, 8'h00); write(24'h003CFC, 8'h80); write(24'h003CFD, 8'h02); write(24'h003CFE, 8'd3);
    write(24'h002BC0, 8'd0); write(24'h002BC1, 8'd0);
    write(24'h003CFA, 8'h03);
    addr = 24'h002BCF; #1; checks = checks + 1; if (!hit || !mb_ovr) begin fails = fails + 1; $display("  the mailbox not answered while on"); end
    read(24'h002BCE, d); check(d, 8'h00, "mailbox +14", 0);
    read(24'h002BCF, d); check(d, 8'h01, "mailbox +15 (running)", 0);

    // the ring fills: 3 frames, then it must wait
    t = 0;
    do begin repeat (2000) @(posedge clk); written(w); t = t + 1; end while (w < 3 && t < 2000);
    check(w[7:0], 8'd3, "frames written (the ring full)", 0);
    repeat (200000) @(posedge clk);
    written(w); check(w[7:0], 8'd3, "frames written, still (no room)", 1);
    for (s = 0; s < 3; s = s + 1) slot_is(s, s);

    // the player has used 2: frames 3 and 4 go into slots 0 and 1
    write(24'h002BC0, 8'd2); write(24'h002BC1, 8'd0);
    t = 0;
    do begin repeat (2000) @(posedge clk); written(w); t = t + 1; end while (w < 5 && t < 2000);
    check(w[7:0], 8'd5, "frames written after 2 used", 0);
    repeat (200000) @(posedge clk);
    written(w); check(w[7:0], 8'd5, "frames written, still", 1);
    slot_is(0, 3); slot_is(1, 4); slot_is(2, 2);

    // off: the count goes back to 0 for the next start, and the mailbox is the command block's again
    write(24'h003CFA, 8'h00);
    addr = 24'h002BCC; #1; checks = checks + 1; if (hit || mb_ovr) begin fails = fails + 1; $display("  the mailbox answered after off"); end

    $display("hx_3d_gen: %0d checks, %0d failed: %0s", checks, fails, fails ? "FAIL" : "PASS");
    $finish;
  end
endmodule
