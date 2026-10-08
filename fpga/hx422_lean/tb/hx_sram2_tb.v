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


module hx_sram2_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  reg         snes_write_n = 1, snes_cpu_clk = 0;
  reg         sd_active = 0, sd_we_n = 1;
  reg  [18:0] sd_addr = 19'd0;
  reg  [7:0]  sd_data = 8'h00;
  reg         mx_req = 0;
  reg         mw_we = 0;
  reg  [18:0] mw_addr = 19'd0;
  reg  [7:0]  mw_data = 8'd0;
  reg  [18:0] mx_addr = 19'd0;
  wire        mx_ack;
  wire [7:0]  mx_rdata;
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
    .mw_we(mw_we), .mw_addr(mw_addr), .mw_data(mw_data),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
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
  integer    mx_errs, mx_done;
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
      @(negedge clk); wr_end = 1;        // the core's SNES_WR_end, as /WR rises
      @(negedge clk); wr_end = 0;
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
    repeat (30) @(negedge clk);                        // a CPU's next access is >= ~27 clocks away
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
    b = 0;                                            // wait for the read pass
    while ((b & 8'h03) != 8'h02) begin repeat (64) @(negedge clk); rd(24'h003C7D, b); end
    repeat (2000) @(negedge clk);                      // a little way into it
    rd(24'h003C7D, b); check("the run is in its read pass", b & 8'h03, 8'h02);
    snes_write(24'h3F6FFF, 8'hEE);                    // offset $FFF: written, not yet read
    rd(24'h003C70, b);
    while (b[0]) begin repeat (64) @(negedge clk); rd(24'h003C70, b); end
    // window writes are queued like any other write now, so this one lands
    // mid-run, and the read pass must find exactly it
    check("a window write mid-run lands", mem.mem[13'h0FFF], 8'hEE);
    check("the read pass reports the byte the CPU changed", b, 8'h06);
    rd(24'h003C76, x); rd(24'h003C75, hi); rd(24'h003C74, lo);
    check("...at the address the CPU wrote", {x, hi, lo}, 24'h000FFF);

    // ---- 8. G1: an SD DMA block lands at the MCU address, byte-exact ----
    mem.violations = 0;
    // L = 6: this model is datasheet-pessimistic (floor 6); the cart measured
    // 4 and runs at 5. The sweep tests above are what prove a short L fails.
    wr(24'h003C72, 8'd6);
    for (i = 0; i < 48; i = i + 1) mem.mem[19'h23450 + i] = 8'hEE;   // guards around it
    wr(24'h003C80, 8'h00);                                            // clear the counts
    sd_block(19'h23456, 40);
    repeat (20) @(negedge clk);                                       // the FIFO drains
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

    // ---- 9. G2: mixer reads interleave with an SD block, neither loses ----
    for (i = 0; i < 64; i = i + 1) mem.mem[19'h40000 + i] = 8'hA0 ^ i[7:0];
    wr(24'h003C80, 8'h00);
    mx_errs = 0; mx_done = 0;
    fork
      sd_block(19'h50000, 96);
      begin : mixer_reads
        integer m;
        for (m = 0; m < 64; m = m + 1) begin
          @(negedge clk); mx_addr = 19'h40000 + m; mx_req = 1;
          @(posedge clk); while (!mx_ack) @(posedge clk);
          #1 if (mx_rdata !== (8'hA0 ^ m[7:0])) mx_errs = mx_errs + 1;
          mx_req = 0;
          mx_done = mx_done + 1;
        end
      end
    join
    repeat (20) @(negedge clk);
    check("mixer reads all came back", mx_done, 64);
    check("mixer reads correct under SD traffic", mx_errs, 0);
    for (i = 0; i < 96; i = i + 1) check("SD bytes intact under mixer traffic", mem.mem[19'h50000 + i], sdbyte(i));
    rd(24'h003C87, b);
    check("SD FIFO never overflowed", b & 8'h80, 8'h00);
    if ((b & 8'h07) > 3) begin $display("FAIL SD FIFO reached %0d", b & 7); fails = fails + 1; end
    check("contention met the chip's timing", mem.violations, 0);

    // ---- 10. G3: MCU burst writes (SPI $CC) land byte-exact, mixer reading too ----
    wr(24'h003C80, 8'h00);
    fork
      begin : burst
        integer m;
        for (m = 0; m < 80; m = m + 1) begin
          @(negedge clk); mw_addr = 19'h61234 + m; mw_data = 8'h3C ^ m[7:0]; mw_we = 1;
          @(negedge clk); mw_we = 0;
          repeat (17) @(negedge clk);       // ~one SPI byte at 42 MHz
        end
      end
      begin : mixer_reads2
        integer m;
        for (m = 0; m < 40; m = m + 1) begin
          @(negedge clk); mx_addr = 19'h40000 + m; mx_req = 1;
          @(posedge clk); while (!mx_ack) @(posedge clk);
          #1 mx_req = 0;
        end
      end
    join
    repeat (20) @(negedge clk);
    for (i = 0; i < 80; i = i + 1) check("an MCU burst byte lands at its address", mem.mem[19'h61234 + i], 8'h3C ^ i[7:0]);
    rd(24'h003C80, lo); check("MCU burst bytes are counted", lo, 8'd80);

    if (fails == 0) $display("PASS hx_sram2: registers, sweep, verify-only, stuck line, window, SD DMA, mixer contention, MCU bursts");
    else            $display("FAIL hx_sram2: %0d checks", fails);
    $finish;
  end
endmodule
