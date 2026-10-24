`timescale 1 ns / 1 ns
// hx_mover_tb.v -- the PSRAM -> second-bus mover (rev 0.38) against a model
// of the two PSRAM chips, the address mux main.v uses, SD DMA bursts that
// seize the bus, slots that come and go, and the real hx_sram2 arbiter with
// a timed SRAM and a mixer that keeps asking for it.
//
// Checked: every byte a job writes, and the bytes either side of it left
// alone; a source above 4 MB that crosses a 64 KB step; an odd destination;
// an odd length rounding down to whole words; a zero length moving nothing;
// a start while busy ignored, and the next job loaded during one; exactly
// one PSRAM read per word and one SRAM write per byte; the counters; the
// bus rules (start only in a slot, let go of the bus the moment the SD DMA
// takes it, keep accesses short); and that the mixer is never starved.
module hx_mover_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg   [7:0] din = 8'h00;
  wire        reg_hit, busy, active;
  wire  [7:0] dout;
  wire [23:0] e_addr;
  integer     fails = 0;

  always #5.208 clk = ~clk;                // 96 MHz

  reg slot = 0, sd_dma = 0;
  wire [15:0] ROM_DATA;

  wire        b2_req, b2_ack;
  wire [18:0] b2_addr;
  wire  [7:0] b2_data;

  reg         j_go = 0;                    // the job port (rev 0.42: the mixer's feeder)
  reg  [23:0] j_src = 24'd0;
  reg  [18:0] j_dst = 19'd0;
  reg  [15:0] j_len = 16'd0;

  hx_mover dut (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
                .reg_hit(reg_hit), .dout(dout),
                .slot(slot), .blocked(sd_dma), .active(active),
                .psram_addr(e_addr), .rom_data_in(ROM_DATA), .busy(busy),
                .j_go(j_go), .j_src(j_src), .j_dst(j_dst), .j_len(j_len),
                .b2_req(b2_req), .b2_addr(b2_addr), .b2_data(b2_data), .b2_ack(b2_ack));

  // ---- the second bus: the real arbiter, a timed SRAM, and a mixer ----
  reg         mx_req = 0;
  reg  [18:0] mx_addr = 19'd0;
  wire        mx_ack;
  wire  [7:0] mx_rdata;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;

  hx_sram2 bus (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(), .dout(),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .mv_req(b2_req), .mv_addr(b2_addr), .mv_data(b2_data), .mv_ack(b2_ack),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(1'b0), .ae_addr(19'd0), .ae_ack(), .ae_rdata(),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  // the mixer: a request every so often, held until its ack. Heavy (about
  // half the bus) for the correctness jobs; light (~20%, a bit under the
  // real mixer's worst: 16 voices x 4 taps x 46.875 kHz) for the rate job
  integer mx_acks = 0, mx_wait = 0, mx_worst = 0;
  reg [15:0] mxc = 16'h1234;
  reg        mx_light = 0;
  always @(posedge clk) begin
    mxc <= mxc * 16'd25173 + 16'd13849;
    if (mx_ack) begin
      mx_req  <= 1'b0;
      mx_acks <= mx_acks + 1;
      if (mx_wait > mx_worst) mx_worst <= mx_wait;
    end else if (~mx_req && (mx_light ? (mxc[11:7] == 5'd3) : (mxc[9:7] == 3'd3))) begin
      mx_req  <= 1'b1;
      mx_addr <= {mxc[14:0], 4'd0};
      mx_wait <= 0;
    end
    if (mx_req & ~mx_ack) mx_wait <= mx_wait + 1;
  end

  // the mover's SRAM writes, counted at each ack; its port contract
  integer writes = 0;
  reg     req_d = 0;
  reg [18:0] addr_d;
  reg  [7:0] data_d;
  always @(posedge clk) begin
    if (b2_ack) writes = writes + 1;
    if (req_d & ~b2_ack & (~b2_req | (b2_addr !== addr_d) | (b2_data !== data_d))) begin
      $display("FAIL the mover changed or dropped a request before its ack"); fails = fails + 1;
    end
    req_d <= b2_req & ~b2_ack; addr_d <= b2_addr; data_d <= b2_data;
  end

  // ---- slots come and go; the SD DMA seizes the bus now and then ----
  // (scarce: a slot one clock in eight, so a read's latency spreads out and
  // a word lands in the same clock as a pop, which steady timing never does)
  reg [15:0] lfsr = 16'hACE1;
  reg        scarce = 0;
  always @(posedge clk) begin
    lfsr <= {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
    slot <= ~sd_dma & (scarce ? (lfsr[2:0] == 3'd0) : (lfsr[2:0] != 3'd0));
  end
  integer sdcnt = 0;
  reg sd_on = 1;                            // off for the clean-rate job
  always @(posedge clk) begin
    sdcnt <= sdcnt + 1;
    if (sdcnt == 3000 && sd_on) sd_dma <= 1'b1;
    if (sdcnt == 3517) begin sd_dma <= 1'b0; sdcnt <= 0; end
  end

  // ---- the arbiter's order: never the mover while the mixer waits ----
  integer both = 0;                         // clocks a word landed as one popped
  always @(posedge clk) begin
    if (bus.g_mv & bus.mx_want) begin
      $display("FAIL the mover was granted over a waiting mixer"); fails = fails + 1;
    end
    if (dut.push & dut.pop) both = both + 1;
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
    if (act_d & ~active & ~sd_d) reads = reads + 1;   // a read completed
  end

  // ---- two 16-bit PSRAM chips, selected by byte address bit 1 ----
  wire        ROM_ADDR22 = e_addr[1];
  wire [21:0] ROM_ADDR   = e_addr[23:2];
  reg [15:0] chip0 [0:524287];
  reg [15:0] chip1 [0:524287];
  function [18:0] cellof(input [21:0] ra);
    cellof = {ra[21:20], ra[16:0]};
  endfunction
  assign ROM_DATA = (active & ~sd_dma) ? ((~ROM_ADDR22) ? chip0[cellof(ROM_ADDR)] : chip1[cellof(ROM_ADDR)])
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

  task load(input [23:0] src, input [18:0] dst, input [15:0] len);
    begin
      wr(24'h003C10, src[7:0]); wr(24'h003C11, src[15:8]); wr(24'h003C12, src[23:16]);
      wr(24'h003C13, dst[7:0]); wr(24'h003C14, dst[15:8]); wr(24'h003C15, {5'd0, dst[18:16]});
      wr(24'h003C16, len[7:0]); wr(24'h003C17, len[15:8]);
    end
  endtask

  task go; wr(24'h003C18, 8'h01); endtask

  task wait_idle;
    integer guard;
    begin
      guard = 0;
      while (busy && guard < 400000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 400000) begin $display("FAIL a job never finished"); fails = fails + 1; end
      repeat (2) @(negedge clk);
    end
  endtask

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want); fails = fails + 1;
    end
  endtask

  function [7:0] patA(input integer k); patA = (k * 5 + 1) & 8'hFF;                   endfunction
  function [7:0] patB(input integer k); patB = ((k * 7) ^ (k >> 8) ^ 8'h3C) & 8'hFF;   endfunction
  localparam [7:0] FILL = 8'hE7;           // what the SRAM held before

  // the SRAM bytes [dst, dst+n) must be pat(k), and the byte either side FILL
  task check_sram(input [255:0] what, input [18:0] dst, input integer n, input integer which);
    integer k, bad;
    reg [7:0] w;
    begin
      bad = 0;
      for (k = 0; k < n; k = k + 1) begin
        w = which ? patB(k) : patA(k);
        if (mem.mem[dst + k] !== w) begin
          if (bad == 0) $display("FAIL %0s: SRAM byte %0d got %h want %h", what, k, mem.mem[dst + k], w);
          bad = bad + 1;
        end
      end
      if (mem.mem[dst - 1] !== FILL) begin $display("FAIL %0s: wrote before its destination", what); bad = bad + 1; end
      if (mem.mem[dst + n] !== FILL) begin $display("FAIL %0s: wrote past its end", what); bad = bad + 1; end
      if (bad) fails = fails + 1;
    end
  endtask

  localparam [23:0] SRC_A = 24'h40FE00;   // above 4 MB, across a 64 KB step
  localparam [23:0] SRC_B = 24'h523402;   // somewhere else
  localparam [18:0] DST_A = 19'h39001;    // the data region, an odd byte
  localparam [18:0] DST_B = 19'h7E000;    // near the chip's end
  localparam [18:0] DST_C = 19'h10000;

  reg [7:0] b, b1, b2, b3;
  integer   i, w0, clk_a;

  initial begin
    for (i = 0; i < 524288; i = i + 1) begin chip0[i] = 16'h0000; chip1[i] = 16'h0000; mem.mem[i] = FILL; end
    for (i = 0; i < 8192; i = i + 1) begin
      psram_set(SRC_A + i, patA(i));
      psram_set(SRC_B + i, patB(i));
    end
    wr(24'h003C72, 8'h06);                  // the SRAM's access length: the model's floor (games set 5)
    repeat (4) @(negedge clk);

    // ---- one job, with the SD DMA cutting in ----
    reads = 0; writes = 0;
    load(SRC_A, DST_A, 16'd4096);
    rd(24'h003C10, b); check("source low reads back", b, SRC_A[7:0]);
    rd(24'h003C15, b); check("destination high reads back", b, {5'd0, DST_A[18:16]});
    rd(24'h003C17, b); check("length high reads back", b, 8'h10);
    rd(24'h003C18, b); check("idle before the start", b, 8'h00);
    go;
    rd(24'h003C18, b); check("busy while moving", b, 8'h01);
    wait_idle;
    check("PSRAM reads, 4096 B", reads, 2048);
    check("SRAM writes, 4096 B", writes, 4096);
    check_sram("job A", DST_A, 4096, 0);
    rd(24'h003C1A, b); rd(24'h003C1B, b1); check("bytes moved", {b1, b}, 16'd4096);
    rd(24'h003C19, b);
    if (b == 8'd0) begin $display("FAIL no retries: the SD DMA never cut into the job"); fails = fails + 1; end

    // ---- the next job loaded during one; a start while busy ignored ----
    for (i = 0; i < 4200; i = i + 1) mem.mem[DST_A - 4 + i] = FILL;
    reads = 0; writes = 0;
    load(SRC_B, DST_B, 16'd2000);
    go;
    load(SRC_A, DST_C, 16'd1000);           // loading is fine...
    go;                                     // ...this start is not: busy
    wait_idle;
    check("PSRAM reads, start while busy", reads, 1000);
    check("SRAM writes, start while busy", writes, 2000);
    check_sram("job B", DST_B, 2000, 1);
    check("DST_C untouched by the ignored start", mem.mem[DST_C], FILL);
    go;                                     // now the loaded job runs
    wait_idle;
    check_sram("the job loaded during B", DST_C, 1000, 0);

    // ---- an odd length rounds down; zero moves nothing ----
    for (i = 0; i < 1100; i = i + 1) mem.mem[DST_C - 4 + i] = FILL;
    writes = 0;
    load(SRC_A, DST_C, 16'd101);
    go;
    wait_idle;
    check("SRAM writes, odd length", writes, 100);
    check_sram("odd length", DST_C, 100, 0);
    writes = 0;
    load(SRC_A, DST_C, 16'd0);
    go;
    rd(24'h003C18, b); check("a zero length never goes busy", b, 8'h00);
    repeat (50) @(negedge clk);
    check("SRAM writes, zero length", writes, 0);

    // ---- the job port: its own source, destination and length, not the
    //      registers' (loaded with another job that must not run) ----
    for (i = 0; i < 700; i = i + 1) mem.mem[DST_C - 4 + i] = FILL;
    load(SRC_A, DST_A, 16'd64);             // the registers' job: not started
    writes = 0;
    @(negedge clk); j_src = SRC_B; j_dst = DST_C; j_len = 16'd600; j_go = 1;
    @(negedge clk); j_go = 0;
    check("busy after a port start", busy, 1);
    wait_idle;
    check("SRAM writes, port job", writes, 600);
    check_sram("port job", DST_C, 600, 1);

    // ---- scarce slots: a word lands as one pops ----
    for (i = 0; i < 4100; i = i + 1) mem.mem[DST_B - 4 + i] = FILL;
    scarce = 1; both = 0;
    load(SRC_B, DST_B, 16'd4096);
    go;
    wait_idle;
    scarce = 0;
    check_sram("scarce slots", DST_B, 4096, 1);
    if (both == 0) begin $display("FAIL scarce slots never landed a word as one popped"); fails = fails + 1; end

    // ---- the rate, with no SD DMA: clocks per byte ----
    sd_on = 0; mx_light = 1; @(negedge clk); wait (sd_dma == 0);
    for (i = 0; i < 8200; i = i + 1) mem.mem[DST_A - 4 + i] = FILL;
    load(SRC_A, DST_A, 16'd8192);
    go;
    wait_idle;
    check_sram("8 KB job", DST_A, 8192, 0);
    rd(24'h003C1C, b); rd(24'h003C1D, b1); rd(24'h003C1E, b2); rd(24'h003C1F, b3);
    clk_a = {b3, b2, b1, b};
    if (clk_a < 8192 * 7 || clk_a > 8192 * 10) begin   // 7 a byte at L = 6, plus the mixer's share
      $display("FAIL clocks for 8 KB out of range: %0d", clk_a); fails = fails + 1;
    end

    // ---- the decode: $3C10-$3C1F in the system banks only ----
    @(negedge clk); addr = 24'h003C10; @(negedge clk); check("hit at $3C10", reg_hit, 1);
    @(negedge clk); addr = 24'h003C1F; @(negedge clk); check("hit at $3C1F", reg_hit, 1);
    @(negedge clk); addr = 24'h803C18; @(negedge clk); check("hit at $80:3C18", reg_hit, 1);
    @(negedge clk); addr = 24'h003C0F; @(negedge clk); check("no hit at $3C0F", reg_hit, 0);
    @(negedge clk); addr = 24'h003C20; @(negedge clk); check("no hit at $3C20", reg_hit, 0);
    @(negedge clk); addr = 24'h403C18; @(negedge clk); check("no hit at $40:3C18 (A22)", reg_hit, 0);
    @(negedge clk); addr = 24'h002C18; @(negedge clk); check("no hit at $2C18", reg_hit, 0);

    if (mx_acks < 100) begin $display("FAIL the mixer starved: %0d acks", mx_acks); fails = fails + 1; end
    // a mover write in flight, then the mixer's read: 2 x (L+1) at L = 6, and slack
    if (mx_worst > 16) begin $display("FAIL the mixer waited %0d clocks behind the mover", mx_worst); fails = fails + 1; end
    check("idle after the jobs", {busy, active}, 2'b00);

    if (fails == 0)
      $display("PASS: hx_mover directed test (8 KB in %0d clocks = %0d.%02d MB/s at 96 MHz, mixer worst wait %0d)",
               clk_a, 8192 * 96 / clk_a, (8192 * 9600 / clk_a) % 100, mx_worst);
    else
      $display("FAIL: %0d checks failed", fails);
    $finish;
  end
endmodule
