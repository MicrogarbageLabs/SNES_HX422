`timescale 1 ns / 1 ns
// hx_mul_tb.v — directed, self-checking test of hx_mul.v (rev 0.35).
// Icarus: iverilog -g2012 -o hx_mul_sim hx_mul_tb.v ../hx_mul.v && vvp -n hx_mul_sim
//
// Edge operands (0, 1, -1, -32768, 32767, ...) against each other, then
// random pairs, all through the bus: byte writes, a 4-clock gap as the
// 65816's next read would leave at the very least, then byte reads.
module hx_mul_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  wire        hit;
  wire [7:0]  dout;
  integer     fails = 0, checks = 0;

  always #5.208 clk = ~clk;          // ~96 MHz

  hx_mul dut (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
              .reg_hit(hit), .dout(dout));

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    begin
      checks = checks + 1;
      if (got !== want) begin
        if (fails < 10) $display("FAIL %0s: got %h want %h", what, got, want);
        fails = fails + 1;
      end
    end
  endtask

  task wr(input [23:0] ad, input [7:0] d);
    begin
      @(negedge clk); addr = ad; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
    end
  endtask

  task rd(input [23:0] ad, output [7:0] d);
    begin
      @(negedge clk); addr = ad;
      #1 d = dout;
    end
  endtask

  task rd32(input [23:0] ad, output [31:0] v);
    reg [7:0] x;
    integer k;
    begin
      for (k = 0; k < 4; k = k + 1) begin rd(ad + k, x); v[k*8 +: 8] = x; end
    end
  endtask

  reg [31:0] got, wu, ws;
  reg [15:0] r16;
  reg [7:0]  x;
  reg [15:0] lastb;

  task one(input [15:0] a, input [15:0] b);
    begin
      wr(24'h003C30, a[7:0]); wr(24'h003C31, a[15:8]);
      wr(24'h003C32, b[7:0]); wr(24'h003C33, b[15:8]);
      lastb = b;
      repeat (4) @(negedge clk);
      wu = {16'd0, a} * {16'd0, b};
      ws = $signed({{16{a[15]}}, a}) * $signed({{16{b[15]}}, b});
      rd32(24'h003C34, got); check("unsigned", got, wu);
      rd32(24'h003C38, got); check("signed", got, ws);
    end
  endtask

  reg [15:0] edges [0:11];
  integer i, j, seed;

  initial begin
    edges[0] = 16'h0000; edges[1] = 16'h0001; edges[2] = 16'hFFFF; edges[3] = 16'h8000;
    edges[4] = 16'h7FFF; edges[5] = 16'h0002; edges[6] = 16'h0100; edges[7] = 16'h00FF;
    edges[8] = 16'h8001; edges[9] = 16'hFF00; edges[10] = 16'h5555; edges[11] = 16'hAAAA;
    repeat (4) @(negedge clk);

    // ---- decode ----
    @(negedge clk); addr = 24'h003C30; #1 check("hit $00:3C30", hit, 1);
    @(negedge clk); addr = 24'h803C3F; #1 check("hit $80:3C3F", hit, 1);
    @(negedge clk); addr = 24'h403C30; #1 check("no hit $40:3C30", hit, 0);
    @(negedge clk); addr = 24'h003C2F; #1 check("no hit $3C2F", hit, 0);
    @(negedge clk); addr = 24'h003C40; #1 check("no hit $3C40", hit, 0);

    // ---- operands read back; a write to $40:3C30 is ignored ----
    wr(24'h003C30, 8'h34); wr(24'h003C31, 8'h12); wr(24'h003C32, 8'hCD); wr(24'h003C33, 8'hAB);
    wr(24'h403C30, 8'hEE);
    rd(24'h003C30, x); check("A lo", x, 8'h34);
    rd(24'h003C31, x); check("A hi", x, 8'h12);
    rd(24'h003C32, x); check("B lo", x, 8'hCD);
    rd(24'h003C33, x); check("B hi", x, 8'hAB);

    // ---- the shifted views: 16-bit reads at odd offsets ----
    one(16'h0180, 16'hFE80);                   // 1.5 * -1.5 in 8.8 = -2.25
    rd(24'h003C39, x); r16[7:0] = x; rd(24'h003C3A, x); r16[15:8] = x;
    check("signed 8.8 view", r16, 16'hFDC0);
    rd(24'h003C35, x); r16[7:0] = x; rd(24'h003C36, x); r16[15:8] = x;
    check("unsigned >> 8 view", r16, wu[23:8]);

    // ---- edges against each other ----
    for (i = 0; i < 12; i = i + 1)
      for (j = 0; j < 12; j = j + 1)
        one(edges[i], edges[j]);

    // ---- random pairs, and one operand changed alone (B stays put) ----
    seed = 422;
    for (i = 0; i < 2000; i = i + 1) one($random(seed), $random(seed));
    wr(24'h003C30, 8'h03); wr(24'h003C31, 8'h00);
    repeat (4) @(negedge clk);
    rd32(24'h003C34, got); check("A changed alone", got, 32'd3 * {16'd0, lastb});

    if (fails == 0) $display("PASS hx_mul: %0d checks", checks);
    else            $display("FAIL hx_mul: %0d of %0d checks", fails, checks);
    $finish;
  end
endmodule
