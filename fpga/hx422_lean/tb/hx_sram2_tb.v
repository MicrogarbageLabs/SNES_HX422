`timescale 1 ns / 100 ps
// hx_sram2_tb.v -- directed, self-checking test of hx_sram2.v (G0).
// Icarus: iverilog -g2012 -o hx_sram2_sim hx_sram2_tb.v ../hx_sram2.v && vvp -n hx_sram2_sim
//
// The SRAM model enforces timing, and when it is violated it returns or
// stores a DEFINITE wrong byte, never X: an X compares as "not unequal" in
// the RTL's != and would let a broken access pass.
//
// Timing (assumed, a typical 45 ns async SRAM plus ~8 ns of pads and board):
//   read: data valid TAA after the address reaches the pins and TOE after OE
//   write: WE low >= TWP; address settled TAS before WE falls and unchanged
//          until after it rises; data settled TDW before WE rises
// With those, L = 6 is the shortest access that works: L = 5 reads at
// 52.1 ns (< TAA) and pulses WE for 31.3 ns (< TWP). The cart's own sweep
// is what gives the real number; this only proves the sweep can see one.

module sram_model (
  input      [18:0] addr,
  input             we_n,
  input             oe_n,
  input      [7:0]  d_in,         // what the FPGA drives, valid when it drives
  input             d_drive,
  output reg [7:0]  dq
);
  parameter real TAA = 53.0, TOE = 20.0, TWP = 35.0, TAS = 1.0, TDW = 25.0;

  reg  [7:0] mem [0:524287];
  reg [18:0] stuck_mask = 19'd0;          // address lines the test ties low
  wire [18:0] ea = addr & ~stuck_mask;

  realtime t_addr = 0, t_oe = 0, t_wf = 0, t_data = 0, t_und = 0;
  integer  violations = 0;

  always @(addr)   t_addr = $realtime;
  always @(d_in)   t_data = $realtime;
  always @(negedge oe_n) t_oe = $realtime;
  reg fell = 1'b0;                        // a real pulse, not power-up's X -> 1
  always @(negedge we_n) begin t_wf = $realtime; fell = 1'b1; end
  always @(negedge d_drive) t_und = $realtime;

  always @(posedge we_n) if (fell) begin : wr
    realtime t_rise;
    reg ok;
    fell = 1'b0;
    t_rise = $realtime;
    #0.1;                                 // let same-edge address/data changes land
    ok = (t_rise - t_wf >= TWP)           // pulse wide enough
       & (t_addr <= t_wf - TAS)           // address settled before the fall, unchanged since
       & (t_data <= t_rise - TDW)         // data settled before the rise, unchanged since
       & (d_drive | (t_und >= t_rise));   // the FPGA drove the data up to the rise
    if (!ok) begin
      violations = violations + 1;
      if (violations <= 3) $display("model: write violation at %0t: pulse %0t addr-settle %0t data-settle %0t drive %b und %0t", $realtime, t_rise - t_wf, t_wf - t_addr, t_rise - t_data, d_drive, t_und);
    end
    mem[ea] = ok ? d_in : (d_in ^ 8'h5A);
  end

  always #1 begin
    if (!oe_n && we_n && !d_drive)
      dq = (($realtime - t_addr >= TAA) && ($realtime - t_oe >= TOE)) ? mem[ea] : (mem[ea] ^ 8'hC3);
    else
      dq = 8'hFF;                         // nobody driving: a pull-up, not X
  end

  integer i;
  initial for (i = 0; i < 524288; i = i + 1) mem[i] = 8'h00;
endmodule

module hx_sram2_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  reg         snes_write_n = 1, snes_cpu_clk = 0;
  reg         sd_active = 0, sd_we_n = 1;
  reg  [18:0] sd_addr = 19'd0;
  reg  [7:0]  sd_data = 8'h00;
  wire        win_hit, reg_hit;
  wire [7:0]  dout;
  wire [18:0] ram_addr;
  wire [7:0]  ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;
  integer     fails = 0;

  always #5.208 clk = ~clk;          // ~96 MHz

  hx_sram2 #(.AW(12)) dut (
    .clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .snes_write_n(snes_write_n), .snes_cpu_clk(snes_cpu_clk),
    .win_hit(win_hit), .reg_hit(reg_hit), .dout(dout),
    .sd_active(sd_active), .sd_addr(sd_addr), .sd_data(sd_data), .sd_we_n(sd_we_n),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  task check(input [8*80-1:0] what, input [31:0] got, input [31:0] want);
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

  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a;
      @(negedge clk); d = dout;
    end
  endtask

  // run the self-test and wait for it, with a ceiling
  task run(input [3:0] mode, input [3:0] len);
    reg [7:0] s;
    integer guard;
    begin
      wr(24'h003C71, {4'd0, mode});
      wr(24'h003C72, {4'd0, len});
      wr(24'h003C70, 8'h01);
      guard = 0;
      s = 8'h01;
      while (s[0] && guard < 200000) begin
        repeat (64) @(negedge clk);
        rd(24'h003C70, s);
        guard = guard + 1;
      end
      if (s[0]) begin $display("FAIL self-test never finished"); fails = fails + 1; end
    end
  endtask

  function [7:0] hash(input [18:0] a);
    hash = a[7:0] ^ a[15:8] ^ {5'd0, a[18:16]};
  endfunction

  reg [7:0]  b, lo, hi, x;
  reg [15:0] errs, runs0, runs1;
  integer    i;

  // a CPU write through the window, with the strobes the core sees
  task snes_write(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; din = d;
      repeat (3) @(negedge clk);
      snes_cpu_clk = 1;
      repeat (2) @(negedge clk);
      snes_write_n = 0;                  // /WR falls after the address is out
      repeat (8) @(negedge clk);
      snes_write_n = 1;
      repeat (2) @(negedge clk);
      snes_cpu_clk = 0;
      repeat (3) @(negedge clk);
    end
  endtask

  // a CPU read through the window: the byte on the pins after an access time
  task snes_read(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a;
      repeat (12) @(negedge clk);        // ~125 ns: inside a 279 ns FastROM cycle
      d = dq;
    end
  endtask

  // An SD DMA block with sd_dma.v's own timing, 8 clocks a byte. Edge 0 of a
  // byte raises the previous strobe, edge 1 latches the high nibble, edge 2
  // advances the address (not before the first byte: stock's NEXTADDR waits
  // for cyclecnt > start), edge 3 drops the strobe, edge 5 the low nibble.
  function [7:0] sdbyte(input integer k);
    sdbyte = (k * 37 + 11) ^ (k >> 3);
  endfunction

  task sd_block(input [18:0] start, input integer n);
    integer k, e;
    begin
      @(posedge clk); #1 sd_active = 1; sd_addr = start;
      repeat (3) @(posedge clk);
      for (k = 0; k < n; k = k + 1) begin
        for (e = 0; e < 8; e = e + 1) begin
          @(posedge clk); #1;
          case (e)
            0: sd_we_n = 1'b1;
            1: sd_data[7:4] = sdbyte(k) >> 4;
            2: if (k > 0) sd_addr = sd_addr + 19'd1;
            3: sd_we_n = 1'b0;
            5: sd_data[3:0] = sdbyte(k);
            default: ;
          endcase
        end
      end
      @(posedge clk); #1 sd_we_n = 1'b1;
      repeat (3) @(posedge clk); #1 sd_active = 0;
    end
  endtask

  initial begin
    repeat (4) @(negedge clk);

    // ---- registers ----
    rd(24'h003C72, b); check("reset access length is 7 (the GSU core's)", b, 8'h07);
    wr(24'h003C72, 8'h01);
    rd(24'h003C72, b); check("access length clamps up to 3", b, 8'h03);
    rd(24'h803C72, b); check("registers mirror into $80-$BF", b, 8'h03);
    rd(24'h003C7E, lo); rd(24'h003C7F, hi); runs0 = {hi, lo};

    // ---- 1. address hash at the GSU core's length: clean ----
    run(4'd0, 4'd7);
    rd(24'h003C70, b); check("L7 hash: done, no mismatch", b, 8'h04);
    rd(24'h003C79, lo); rd(24'h003C7A, hi); check("L7 hash: zero errors", {hi, lo}, 16'd0);
    check("L7 hash: model saw no timing violation", mem.violations, 0);
    for (i = 0; i < 4096; i = i + 257) check("L7 hash: the chip holds the pattern", mem.mem[i], hash(i));
    rd(24'h003C7E, lo); rd(24'h003C7F, hi); runs1 = {hi, lo};
    check("the run counter moved", runs1, runs0 + 16'd1);

    // ---- 2. every pattern, plain and inverted, at L = 6 ----
    for (i = 0; i < 8; i = i + 1) begin
      run(i[3:0], 4'd6);
      rd(24'h003C70, b); check("L6 every pattern passes", b, 8'h04);
    end
    check("L6: model saw no timing violation", mem.violations, 0);

    // ---- 3. too fast: L = 5 must fail, and say where ----
    run(4'd0, 4'd5);
    rd(24'h003C70, b); check("L5 fails (read before TAA, WE too short)", b & 8'h06, 8'h06);
    rd(24'h003C79, lo); rd(24'h003C7A, hi); errs = {hi, lo};
    if (errs != 16'd4096) begin $display("FAIL L5 should miss every byte, missed %0d", errs); fails = fails + 1; end
    rd(24'h003C74, b); check("L5 first failure is address 0", b, 8'h00);
    rd(24'h003C77, b); check("L5 expected byte is the hash of 0", b, hash(0));
    mem.violations = 0;

    // ---- 4. verify-only checks what something else wrote ----
    run(4'd0, 4'd7);                                  // write + verify the hash
    run(4'd8, 4'd7);                                  // verify only: still there
    rd(24'h003C70, b); check("verify-only passes over good data", b, 8'h04);
    run(4'd12, 4'd7);                                 // verify only, inverted: everything wrong
    rd(24'h003C79, lo); rd(24'h003C7A, hi); check("verify-only inverted misses every byte", {hi, lo}, 16'd4096);
    check("verify-only never wrote", mem.mem[5], hash(5));

    // ---- 5. a stuck address line aliases cells, and the hash sees it ----
    mem.stuck_mask = 19'h00200;                       // A9 tied low
    run(4'd0, 4'd7);
    rd(24'h003C70, b); check("stuck A9 is caught by the hash", b & 8'h02, 8'h02);
    rd(24'h003C76, x); rd(24'h003C75, hi); rd(24'h003C74, lo);
    check("stuck A9: first failure at 0, overwritten by its alias $200", {x, hi, lo}, 24'h000000);
    rd(24'h003C78, b); check("stuck A9: address 0 read back the alias's byte", b, hash(19'h200));
    mem.stuck_mask = 19'd0;

    // ---- 6. the SNES window: page register, write, read, aliasing across pages ----
    for (i = 0; i < 64; i = i + 9) begin
      wr(24'h003C73, i[7:0]);
      snes_write(24'h3F6123, 8'h40 + i[7:0]);
    end
    for (i = 0; i < 64; i = i + 9)
      check("window write lands at {page, offset}", mem.mem[{i[5:0], 13'h0123}], 8'h40 + i[7:0]);
    wr(24'h003C73, 8'd27);
    snes_read(24'h3F6123, b); check("window read from page 27", b, 8'h40 + 8'd27);
    snes_read(24'hBF6123, b); check("window mirrors into $BF", b, 8'h40 + 8'd27);
    addr = 24'h3F5FFF; #1;
    check("window decode: $3F:5FFF is outside", {31'd0, win_hit}, 0);
    addr = 24'h3E6000; #1;
    check("window decode: bank $3E is outside", {31'd0, win_hit}, 0);
    addr = 24'h7F6000; #1;
    check("window decode: A22 banks are outside", {31'd0, win_hit}, 0);

    // ---- 7. a window write during a run does not reach the chip. It lands
    //         in the READ pass, after the self-test wrote that cell and before
    //         it reads it back, so a leak would corrupt a byte the test checks.
    wr(24'h003C73, 8'd0);
    wr(24'h003C71, 8'd0); wr(24'h003C72, 8'd15); wr(24'h003C70, 8'h01);
    repeat (4096 * 15 + 2000) @(negedge clk);          // past the write pass
    rd(24'h003C7D, b); check("the run is in its read pass", b & 8'h03, 8'h02);
    snes_write(24'h3F6FFF, 8'hEE);                    // offset $FFF: written, not yet read
    rd(24'h003C70, b);
    while (b[0]) begin repeat (64) @(negedge clk); rd(24'h003C70, b); end
    check("a window write mid-run leaves the run clean", b, 8'h04);
    check("a window write mid-run never reaches the chip", mem.mem[13'h0FFF], hash(19'h0FFF));

    // ---- 8. G1: an SD DMA block lands at the MCU address, byte-exact ----
    mem.violations = 0;
    for (i = 0; i < 48; i = i + 1) mem.mem[19'h23450 + i] = 8'hEE;   // guards around it
    wr(24'h003C80, 8'h00);                                            // clear the counts
    sd_block(19'h23456, 40);
    for (i = 0; i < 40; i = i + 1) check("SD byte lands at start + k", mem.mem[19'h23456 + i], sdbyte(i));
    check("SD leaves the byte before alone", mem.mem[19'h23455], 8'hEE);
    check("SD leaves the byte after alone",  mem.mem[19'h23456 + 40], 8'hEE);
    check("SD writes meet the chip's timing", mem.violations, 0);
    rd(24'h003C80, lo); rd(24'h003C81, hi); rd(24'h003C82, x);
    check("SD byte counter", {x, hi, lo}, 24'd40);
    rd(24'h003C83, b); check("SD block counter", b, 8'd1);
    rd(24'h003C86, x); rd(24'h003C85, hi); rd(24'h003C84, lo);
    check("SD last address", {x, hi, lo}, 24'h23456 + 24'd39);
    wr(24'h003C73, 8'h11);                                            // $23456 = page $11, $1456
    snes_read(24'h3F7456, b); check("the window reads what the SD DMA wrote", b, sdbyte(0));
    wr(24'h003C80, 8'h00);
    rd(24'h003C80, b); check("writing $3C80 clears the counts", b, 8'h00);
    rd(24'h003C70, b); check("an SD block is not a self-test run", b & 8'h01, 8'h00);

    if (fails == 0) $display("PASS hx_sram2: registers, sweep, verify-only, stuck line, window, SD DMA");
    else            $display("FAIL hx_sram2: %0d checks", fails);
    $finish;
  end
endmodule
