`timescale 1 ns / 1 ns
// hx_sys_tb.v — directed, self-checking test of hx_sys.v (T4).
// Icarus: iverilog -g2012 -o hx_sys_sim hx_sys_tb.v ../hx_sys.v && vvp -n hx_sys_sim
module hx_sys_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         rd_start = 0, wr_end = 0, dead = 0;
  reg  [7:0]  din = 8'h00;
  wire        sys_hit, vec_hit, armed, yield_o;
  wire [7:0]  dout;
  integer     fails = 0;

  always #5.208 clk = ~clk;          // ~96 MHz

  hx_sys dut (.clk(clk), .addr_q(addr), .addr_ram(addr[9:0]), .rd_start(rd_start),
              .wr_end(wr_end), .din(din), .snes_dead(dead), .sys_hit(sys_hit),
              .vec_hit(vec_hit), .dout(dout), .armed_o(armed), .yield_o(yield_o));

  task check(input [255:0] what, input [63:0] got, input [63:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask

  // a read: strobe, then give the BRAM a cycle, as the real bus does
  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a;
      @(negedge clk); rd_start = 1;
      @(negedge clk); rd_start = 0;
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  reg [7:0]  b;
  reg [63:0] t0, t1;
  integer    i;

  task read_ticks(output [63:0] t);
    reg [7:0] x;
    integer k;
    begin
      t = 0;
      rd(24'h003C08, x); t[7:0] = x;
      for (k = 1; k < 8; k = k + 1) begin
        repeat (200) @(negedge clk);          // the counter keeps running meanwhile
        rd(24'h003C08 + k, x);
        t[k*8 +: 8] = x;
      end
    end
  endtask

  initial begin
    repeat (4) @(negedge clk);

    // ---- ISR RAM: write a pattern through two mirrors, read it back ----
    for (i = 0; i < 1024; i = i + 1) wr(24'h003000 + i, i[7:0] ^ 8'h5A);
    for (i = 0; i < 1024; i = i + 97) begin
      rd(24'h803000 + i, b);                  // bank $80 mirror
      check("isr ram readback", b, i[7:0] ^ 8'h5A);
    end
    @(negedge clk); addr = 24'h003000; #1 check("isr hit $00:3000", sys_hit, 1);
    @(negedge clk); addr = 24'h403000; #1 check("no hit in $40:3000", sys_hit, 0);
    @(negedge clk); addr = 24'h003400; #1 check("no hit at $3400", sys_hit, 0);
    @(negedge clk); addr = 24'h002FFF; #1 check("no hit at $2FFF", sys_hit, 0);

    // ---- disarmed: no vector is intercepted ----
    @(negedge clk); addr = 24'h00FFEA; #1 check("disarmed NMI not served", vec_hit, 0);

    // ---- arm; the table holds $3E0.. = pattern ----
    wr(24'h003C00, 8'h01);
    rd(24'h003C00, b); check("armed readback", b, 8'h01);
    rd(24'h00FFEA, b); check("NMI vector from BRAM", {vec_hit, b}, {1'b1, 8'hEA ^ 8'h5A});
    rd(24'h00FFEE, b); check("IRQ vector from BRAM", {vec_hit, b}, {1'b1, 8'hEE ^ 8'h5A});
    rd(24'h00FFFA, b); check("emu NMI from BRAM",    {vec_hit, b}, {1'b1, 8'hFA ^ 8'h5A});
    rd(24'h00FFFF, b); check("emu IRQ hi from BRAM", {vec_hit, b}, {1'b1, 8'hFF ^ 8'h5A});
    @(negedge clk); addr = 24'h00FFFD; #1 check("RESET hi never served", vec_hit, 0);
    @(negedge clk); addr = 24'hC0FFEA; #1 check("bank $C0 not intercepted", vec_hit, 0);
    @(negedge clk); addr = 24'h80FFEA; #1 check("bank $80 not intercepted", vec_hit, 0);
    @(negedge clk); addr = 24'h00FFDF; #1 check("$FFDF not intercepted", vec_hit, 0);

    // ---- the yield bit: the promise the audio filler runs on (T8) ----
    check("yield starts clear", yield_o, 0);
    wr(24'h003C02, 8'h01);
    check("yield set", yield_o, 1);
    rd(24'h003C02, b); check("yield readback", b, 8'h01);
    wr(24'h003C02, 8'h00);
    check("yield cleared", yield_o, 0);
    wr(24'h003C02, 8'h01);
    wr(24'h003C00, 8'h01);                       // arming must not disturb it
    check("yield survives arming", yield_o, 1);

    // ---- a RESET vector fetch disarms, and records that it was armed ----
    rd(24'h00FFFC, b);
    check("reset fetch disarms", armed, 0);
    rd(24'h003C01, b); check("armed-at-reset flag", b, 8'h01);
    check("a reset revokes the yield", yield_o, 0);
    @(negedge clk); addr = 24'h00FFEA; #1 check("NMI not served after reset", vec_hit, 0);
    rd(24'h00FFFC, b);
    rd(24'h003C01, b); check("flag sticky over a second reset", b, 8'h01);
    wr(24'h003C00, 8'h01);
    rd(24'h003C01, b); check("arming clears the flag", b, 8'h00);

    // ---- a console reset as the cart does it: the clock stops for a
    //      while (reset held), then the CPU fetches RESET ----
    check("re-armed", armed, 1);
    @(negedge clk); dead = 1; repeat (5) @(negedge clk); dead = 0; @(negedge clk);
    check("dead clock disarms", armed, 0);
    rd(24'h00FFFC, b);
    rd(24'h003C01, b); check("dead then RESET fetch: flag set", b, 8'h01);

    // ---- a held reset condition must not swallow writes ----
    //  This is the bug that cost days on the cart. The disarm used to be a
    //  level test sitting in front of these writes, so while the core
    //  believed the clock was dead it dropped every write to ARMED and
    //  YIELD without a trace -- no vblank handler, so no pad reads, and no
    //  audio refill window, from one stuck signal.
    @(negedge clk); dead = 1;
    repeat (4) @(negedge clk);
    wr(24'h003C00, 8'h01);
    check("ARMED takes while the clock reads dead", armed, 1);
    rd(24'h003C00, b); check("ARMED reads back while dead", b, 8'h01);
    wr(24'h003C02, 8'h01);
    check("YIELD takes while the clock reads dead", yield_o, 1);
    @(negedge clk); dead = 0; @(negedge clk);
    // and a fresh reset still disarms, as T4 needs
    @(negedge clk); dead = 1; repeat (3) @(negedge clk); dead = 0; @(negedge clk);
    check("a new reset event still disarms", armed, 0);
    check("and still revokes the yield", yield_o, 0);
    @(negedge clk); addr = 24'h00FFEA; #1 check("NMI not served after console reset", vec_hit, 0);

    // ---- a fresh arm with no reset since: flag clear ----
    wr(24'h003C00, 8'h01);
    rd(24'h003C01, b); check("armed, no reset: flag clear", b, 8'h00);
    wr(24'h003C00, 8'h00);
    rd(24'h003C01, b); check("game disarming is not a reset", b, 8'h00);

    // ---- tick counter: exactly one tick per 96 clocks ----
    read_ticks(t0);
    repeat (96 * 5000) @(negedge clk);
    read_ticks(t1);
    // each read_ticks spans 7 * (200 + 5) + 5 clocks between latching the two
    // samples' low bytes it doesn't matter: both latch at the $3C08 read, so
    // the difference is 5000 us plus the clocks spent in the first read_ticks.
    check("ticks advance 1 per 96 clocks (5000 us, +/-1 +read time)",
          ((t1 - t0) >= 64'd5000 && (t1 - t0) <= 64'd5020) ? 64'd1 : 64'd0, 64'd1);

    // ---- latch consistency: force a carry across byte 0 -> 1 mid-read ----
    // Put the counter just below a byte-0 wrap, latch, let it wrap, then read
    // the upper bytes: they must still be the latched (pre-wrap) value.
    dut.ticks = 64'h0000_0001_FFFF_FFFE;
    rd(24'h003C08, b); check("latched low byte", b, 8'hFE);
    repeat (96 * 4) @(negedge clk);                 // counter now past 2_0000_0000
    rd(24'h003C0B, b); check("byte 3 from the latch, not live", b, 8'hFF);
    rd(24'h003C0C, b); check("byte 4 from the latch, not live", b, 8'h01);

    if (fails == 0) $display("PASS: hx_sys directed test");
    else            $display("FAIL: %0d checks failed", fails);
    $finish;
  end
endmodule
