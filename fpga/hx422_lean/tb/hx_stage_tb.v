`timescale 1 ns / 1 ns
// hx_stage_tb.v — the staging copier (F1) against a model of the two PSRAM
// chips, with the address mux main.v uses, SD DMA bursts that seize the bus,
// and slots that come and go.
//
// Checked: every byte of the window after a copy, through the SNES's own
// byte reads in both banks; a source that crosses a 64 KB boundary and sits
// above 4 MB (the ring's banks); exactly one PSRAM read per window word; the
// decode edges; a start while busy being ignored; and the bus rules -- start
// only in a slot, let go within a clock of the SD DMA, keep accesses short.
module hx_stage_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg   [7:0] din = 8'h00;
  wire        stage_hit, reg_hit, busy, active;
  wire  [7:0] dout;
  wire [23:0] e_addr;
  integer     fails = 0;

  always #5.208 clk = ~clk;

  reg slot = 0, sd_dma = 0;
  wire [15:0] ROM_DATA;

  wire        b2_req, b2_ack;
  wire [18:0] b2_addr;
  wire  [7:0] b2_rdata;

  hx_stage dut (.clk(clk), .addr_q(addr), .addr_lo(addr[16:0]), .wr_end(wr_end),
                .din(din), .stage_hit(stage_hit), .reg_hit(reg_hit), .dout(dout),
                .slot(slot), .blocked(sd_dma), .active(active),
                .psram_addr(e_addr), .rom_data_in(ROM_DATA), .busy(busy),
                .b2_req(b2_req), .b2_addr(b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata));

  // ---- the second bus (rev 0.32): the real arbiter and a timed SRAM, with a
  // mixer that keeps asking, so the copier only ever gets what is left ----
  reg         mx_req = 0;
  reg  [18:0] mx_addr = 19'd0;
  wire        mx_ack;
  wire  [7:0] mx_rdata;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;
  wire        s_hit;
  wire  [7:0] s_dout;

  hx_sram2 bus (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(s_hit), .dout(s_dout),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .st_req(b2_req), .st_addr(b2_addr), .st_ack(b2_ack), .st_rdata(b2_rdata),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(1'b0), .ae_addr(19'd0), .ae_ack(), .ae_rdata(),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  // the mixer: a request every so often, held until its ack
  integer mx_acks = 0, mx_wait = 0, mx_worst = 0;
  reg [15:0] mxc = 16'h1234;
  always @(posedge clk) begin
    mxc <= mxc * 16'd25173 + 16'd13849;
    if (mx_ack) begin
      mx_req  <= 1'b0;
      mx_acks <= mx_acks + 1;
      if (mx_wait > mx_worst) mx_worst <= mx_wait;
    end else if (~mx_req && mxc[9:7] == 3'd3) begin
      mx_req  <= 1'b1;
      mx_addr <= {mxc[14:0], 4'd0};
      mx_wait <= 0;
    end
    if (mx_req & ~mx_ack) mx_wait <= mx_wait + 1;
  end

  // copier reads on the second bus, counted at each ack
  integer b2_reads = 0;
  always @(posedge clk) if (b2_ack) b2_reads = b2_reads + 1;

  // ---- slots: main.v hands the engine every cycle no MCU access wants;
  // here they come and go pseudo-randomly so "only in a slot" is tested ----
  reg [15:0] lfsr = 16'hACE1;
  always @(posedge clk) begin
    lfsr <= {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
    slot <= ~sd_dma & (lfsr[2:0] != 3'd0);
  end

  // ---- SD DMA bursts, which seize the whole bus ----
  integer sdcnt = 0;
  always @(posedge clk) begin
    sdcnt <= sdcnt + 1;
    if (sdcnt == 3000) sd_dma <= 1'b1;
    if (sdcnt == 3517) begin sd_dma <= 1'b0; sdcnt <= 0; end
  end

  // ---- bus rules ----
  integer act_len = 0;
  reg act_d = 0, slot_d = 0, sd_d = 0;
  integer reads = 0;
  always @(posedge clk) begin
    if (active) act_len <= act_len + 1; else act_len <= 0;
    if (act_len > 9) begin
      $display("FAIL an access ran past its length"); fails = fails + 1;
    end
    slot_d <= slot; act_d <= active; sd_d <= sd_dma;
    if (active & ~act_d & ~slot_d) begin
      $display("FAIL started an access outside a slot"); fails = fails + 1;
    end
    if (active & sd_dma & sd_d) begin
      $display("FAIL still holding the bus during an SD DMA burst"); fails = fails + 1;
    end
    // a completed read: the access ends with the bus not seized
    if (act_d & ~active & ~sd_d) reads = reads + 1;
  end

  // ---- the address mux, as main.v has it for the engine ----
  wire        ROM_ADDR22 = e_addr[1];
  wire [21:0] ROM_ADDR   = e_addr[23:2];
  wire        ROM_1CE    = ROM_ADDR22;
  wire        ROM_2CE    = ~ROM_ADDR22;

  // ---- two 16-bit PSRAM chips, selected by byte address bit 1. The model
  // keeps byte-address bits 23-22 and 18-2, so a source above 4 MB is not
  // the same cellof as one below it: dropping bit 22 reads the wrong pattern.
  reg [15:0] chip0 [0:524287];
  reg [15:0] chip1 [0:524287];
  function [18:0] cellof(input [21:0] ra);
    cellof = {ra[21:20], ra[16:0]};
  endfunction
  // A read is valid only while the engine owns the bus and the DMA doesn't.
  assign ROM_DATA = (active & ~sd_dma) ? ((~ROM_1CE) ? chip0[cellof(ROM_ADDR)] : chip1[cellof(ROM_ADDR)])
                                       : 16'hDEAD;

  task psram_set(input [23:0] p, input [7:0] v);
    reg [18:0] c;
    begin
      c = cellof(p[23:2]);
      if (p[1]) begin
        if (p[0]) chip1[c][7:0] = v; else chip1[c][15:8] = v;
      end else begin
        if (p[0]) chip0[c][7:0] = v; else chip0[c][15:8] = v;
      end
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
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  task start(input [23:0] src);
    begin
      wr(24'h003C10, src[7:0]); wr(24'h003C11, src[15:8]); wr(24'h003C12, src[23:16]);
    end
  endtask

  task wait_idle;
    integer guard;
    begin
      guard = 0;
      while (busy && guard < 400000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 400000) begin $display("FAIL copy never finished"); fails = fails + 1; end
      repeat (2) @(negedge clk);           // the monitor counts the last read a clock later
    end
  endtask

  // window byte i, as the SNES addresses it
  function [23:0] win(input integer i);
    win = (i < 8192) ? (24'h306000 + i) : (24'h316000 + (i - 8192));
  endfunction

  function [7:0] patA(input integer k); patA = (k * 5 + 1) & 8'hFF;              endfunction
  function [7:0] patB(input integer k); patB = ((k * 7) ^ (k >> 8) ^ 8'h3C) & 8'hFF; endfunction
  function [7:0] patX(input integer k); patX = (k * 3 + 8'h91) & 8'hFF;           endfunction
  function [7:0] patC(input integer k); patC = (k * 11 + (k >> 9) + 8'h27) & 8'hFF; endfunction
  function [7:0] patD(input integer k); patD = ((k * 13) ^ (k >> 7) ^ 8'h5A) & 8'hFF; endfunction

  task check_window(input [255:0] what, input integer which);
    integer i, bad;
    reg [7:0] b, w;
    begin
      bad = 0;
      for (i = 0; i < 8704; i = i + 1) begin
        rd(win(i), b);
        w = (which == 0) ? patA(i) : (which == 1) ? patB(i) : (which == 2) ? patC(i) : patD(i);
        if (b !== w) begin
          if (bad == 0) $display("FAIL %0s: window byte %0d got %h want %h", what, i, b, w);
          bad = bad + 1;
        end
      end
      if (bad) fails = fails + 1;
    end
  endtask

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want); fails = fails + 1;
    end
  endtask

  localparam [23:0] SRC_A = 24'h40FE00;   // the ring's banks, across a 64 KB step
  localparam [23:0] SRC_X = 24'h00FE00;   // the same cells with bit 22 dropped
  localparam [23:0] SRC_B = 24'h523402;   // somewhere else entirely
  localparam [18:0] S2_C  = 19'h7DE00;  // bus 2: ends on the chip's last byte
  localparam [18:0] S2_D  = 19'h12345;  // bus 2: an odd start

  reg [7:0] b;
  integer   i, r0;

  initial begin
    for (i = 0; i < 524288; i = i + 1) begin chip0[i] = 16'h0000; chip1[i] = 16'h0000; end
    for (i = 0; i < 8704; i = i + 1) begin
      psram_set(SRC_A + i, patA(i));
      psram_set(SRC_X + i, patX(i));
      psram_set(SRC_B + i, patB(i));
      mem.mem[S2_C + i] = patC(i);
      mem.mem[S2_D + i] = patD(i);
    end
    repeat (4) @(negedge clk);

    // ---- one copy, read back through both banks ----
    reads = 0;
    start(SRC_A);
    rd(24'h003C13, b); check("busy reads 1 while copying", b, 8'h01);
    wait_idle;
    check("PSRAM reads per copy", reads, 4352);
    check_window("copy A", 0);
    rd(24'h003C13, b); check("busy reads 0 when done", b, 8'h00);
    rd(24'h003C10, b); check("source low reads back", b, SRC_A[7:0]);
    rd(24'h003C11, b); check("source mid reads back", b, SRC_A[15:8]);
    rd(24'h003C12, b); check("source high reads back", b, SRC_A[23:16]);

    // ---- a second copy replaces all of it; a start while busy is ignored ----
    reads = 0;
    start(SRC_B);
    wr(24'h003C10, SRC_A[7:0]); wr(24'h003C11, SRC_A[15:8]);   // preload is fine
    wr(24'h003C12, SRC_A[23:16]);                                // this start is not
    wait_idle;
    check("PSRAM reads, start while busy", reads, 4352);
    check_window("copy B, then a start while busy", 1);

    // ---- the A22 mirror and the decode edges ----
    rd(24'hB06000, b); check("mirror $B0:6000", b, patB(0));
    rd(24'hB161FF, b); check("mirror $B1:61FF", b, patB(8703));
    @(negedge clk); addr = 24'h305FFF; @(negedge clk); check("no hit at $30:5FFF", stage_hit, 0);
    @(negedge clk); addr = 24'h308000; @(negedge clk); check("no hit at $30:8000", stage_hit, 0);
    @(negedge clk); addr = 24'h316200; @(negedge clk); check("no hit at $31:6200", stage_hit, 0);
    @(negedge clk); addr = 24'h326000; @(negedge clk); check("no hit at $32:6000", stage_hit, 0);
    @(negedge clk); addr = 24'h2F6000; @(negedge clk); check("no hit at $2F:6000", stage_hit, 0);
    @(negedge clk); addr = 24'h706000; @(negedge clk); check("no hit at $70:6000 (A22)", stage_hit, 0);
    @(negedge clk); addr = 24'h3061FF; @(negedge clk); check("hit at $30:61FF", stage_hit, 1);
    @(negedge clk); addr = 24'h316000; @(negedge clk); check("hit at $31:6000", stage_hit, 1);
    @(negedge clk); addr = 24'h3161FF; @(negedge clk); check("hit at $31:61FF", stage_hit, 1);
    @(negedge clk); addr = 24'h307FFF; @(negedge clk); check("hit at $30:7FFF", stage_hit, 1);
    @(negedge clk); addr = 24'h317FFF; @(negedge clk); check("no hit at $31:7FFF", stage_hit, 0);
    @(negedge clk); addr = 24'h003C0F; @(negedge clk); check("no reg hit at $3C0F", reg_hit, 0);
    @(negedge clk); addr = 24'h003C20; @(negedge clk); check("no reg hit at $3C20", reg_hit, 0);

    // ---- back to A: the window follows the latest copy, no leftovers ----
    start(SRC_A);
    wait_idle;
    check_window("copy A again", 0);

    // ---- rev 0.32: the second bus as the source ----
    wr(24'h003C15, 8'h03);                  // bus 2, into window 1 (rev 0.33)
    rd(24'h003C15, b); check("source select reads back", b, 8'h03);
    reads = 0; b2_reads = 0; mx_acks = 0; mx_worst = 0;
    start({5'd0, S2_C});
    wr(24'h003C15, 8'h00);                  // too late: source and window were taken at its start
    wait_idle;
    wr(24'h003C16, 8'h01);                  // read window 1
    check("PSRAM reads in a bus-2 copy", reads, 0);
    check("bus-2 reads per copy", b2_reads, 8704);
    check_window("bus-2 copy to the chip's last byte", 2);
    wr(24'h003C16, 8'h00);
    if (mx_acks < 100) begin $display("FAIL the mixer starved: %0d acks", mx_acks); fails = fails + 1; end
    // at most one copier access in flight, then its own: 2 x (L+1), L = 7
    if (mx_worst > 17) begin $display("FAIL the mixer waited %0d clocks behind the copier", mx_worst); fails = fails + 1; end

    wr(24'h003C15, 8'h01);
    b2_reads = 0;
    start({5'd0, S2_D});                    // an odd byte address
    wait_idle;
    check("bus-2 reads, odd start", b2_reads, 8704);
    check_window("bus-2 copy from an odd address", 3);

    // ---- and back to PSRAM: the source is chosen per copy ----
    wr(24'h003C15, 8'h00);
    reads = 0; b2_reads = 0;
    start(SRC_B);
    wait_idle;
    check("no bus-2 reads in a PSRAM copy", b2_reads, 0);
    check("PSRAM reads after bus 2", reads, 4352);
    check_window("PSRAM copy after bus 2", 1);

    // ---- rev 0.33: two windows. Window 0 holds B now; fill window 1 with A
    // while the SNES reads window 0 the whole time ----
    wr(24'h003C15, 8'h02);                  // PSRAM source, into window 1
    rd(24'h003C15, b); check("window select reads back", b, 8'h02);
    start(SRC_A);
    check_window("window 0 read during a copy into window 1", 1);
    wait_idle;
    check_window("window 0 after a copy into window 1", 1);
    wr(24'h003C16, 8'h01);
    rd(24'h003C16, b); check("read select reads back", b, 8'h01);
    check_window("window 1", 0);
    wr(24'h003C15, 8'h00);                  // window 0 again; still reading 1
    start(SRC_A);
    check_window("window 1 read during a copy into window 0", 0);
    wait_idle;
    wr(24'h003C16, 8'h00);
    check_window("window 0 refilled", 0);

    // ---- the SD DMA did interrupt copies, and the retries counted it ----
    rd(24'h003C14, b);
    if (b == 8'd0) begin $display("FAIL no retries: the SD DMA never overlapped a copy"); fails = fails + 1; end

    check("idle after the copies", {busy, active}, 2'b00);

    if (fails == 0) $display("PASS: hx_stage directed test (retries %0d)", b);
    else            $display("FAIL: %0d checks failed", fails);
    $finish;
  end
endmodule
