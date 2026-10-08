`timescale 1 ns / 1 ns
// ============================================================
//  hx_audio_tb.v — the mixer, its queues and the filler (T8).
//
//  The whole chain as the core wires it: hx_audio's filler and queues, the
//  two-client arbiter, hx_eng_psram, and a model of the two PSRAM chips
//  taken from hx_eng_psram_tb. The copy engine's port is driven here too,
//  so the arbiter is exercised the way the core will.
//
//  The checks are exact, not "it made some noise". With a channel's step
//  set to exactly 1.0 and linear interpolation, the mixer's output for a
//  frame is one source sample, so every frame has a known right answer and
//  a wrong queue shows up immediately.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_audio_tb;

  reg clk = 0;
  always #5.208 clk = ~clk;                 // 96 MHz

  integer fails = 0;
  integer frame = 0;

  // ---- SNES-side register bus ----
  reg [23:0] addr_q = 24'h000000;
  reg        wr_end = 0;
  reg  [7:0] din = 0;
  wire       areg_hit;
  wire [7:0] aud_dout;

  reg        yield = 1;
  reg        snes_dead = 0;
  reg        sample_req = 0;

  wire       FILL_REQ, FILL_WE, FILL_ACK;
  wire [23:0] FILL_ADDR;
  wire [15:0] FILL_WDATA, FILL_RDATA;
  wire       MIX_EN;
  wire signed [15:0] MIX_L, MIX_R;

  //  PSRAM requests raised by the FILLER, counted at the wire. The point
  //  of the rework is that a streamed voice costs PSRAM nothing, and
  //  HX_MIX_REQS cannot show that: it counts hungry visits whatever the
  //  source. Only the request line itself can.
  integer fill_reqs = 0;
  always @(posedge clk) if (FILL_REQ) fill_reqs = fill_reqs + 1;

  // ---- the stream lanes, the real module ----
  //  The filler reads these; the bench writes them through the same byte
  //  interface hx_stream_cmd drives, so a lane is filled here exactly the
  //  way the ARM will fill it.
  wire        STR_LANE;
  wire  [9:0] STR_OFF;
  wire [15:0] STR_DATA;
  wire [23:0] STR_WR0, STR_WR1;
  //  The filler's published read positions. Never wired in before, which is
  //  half of why the deadlock got to the cart: the number the ARM bases its
  //  room calculation on was not observable from any bench.
  wire [23:0] STR_RD0, STR_RD1;
  //  The filler's live offset, so the published position can be checked
  //  against what it is meant to mirror instead of merely against zero.
  wire [23:0] f_off_probe = dut.f_off;

  reg         sb_set = 1'b0;
  reg  [11:0] sb_addr = 12'd0;
  reg         sb_wr = 1'b0;
  reg  [7:0]  sb_data = 8'd0;

  hx_stream_buf lanes (
    .mcu_rst_wr(1'b0), .mcu_rst_lane(1'b0),
    .clk(clk), .rst(1'b0),
    .mcu_set_addr(sb_set), .mcu_addr(sb_addr), .mcu_wr(sb_wr), .mcu_data(sb_data),
    .f_lane(STR_LANE), .f_off(STR_OFF), .f_data(STR_DATA),
    .wr_pos0(STR_WR0), .wr_pos1(STR_WR1)
  );

  hx_audio #(.N(16), .CHW(4)) dut (
    .clk(clk), .addr_q(addr_q), .wr_end(wr_end), .din(din),
    .areg_hit(areg_hit), .dout(aud_dout), .yield(yield), .snes_dead(snes_dead),
    .psram_req(FILL_REQ), .psram_we(FILL_WE), .psram_addr(FILL_ADDR),
    .psram_wdata(FILL_WDATA), .psram_rdata(FILL_RDATA), .psram_ack(FILL_ACK),
    .str_lane(STR_LANE), .str_off(STR_OFF), .str_data(STR_DATA),
    .str_wrpos0(STR_WR0), .str_wrpos1(STR_WR1),
    .str_rdpos0(STR_RD0), .str_rdpos1(STR_RD1),
    .sample_req(sample_req), .mix_en(MIX_EN), .mix_l(MIX_L), .mix_r(MIX_R)
  );

  //  Fill a lane the way the ARM does: set the byte address once, then
  //  nothing but data.
  task lane_write(input ln, input [9:0] off, input [15:0] v);
    begin
      @(posedge clk); sb_set <= 1'b1; sb_addr <= {ln, off, 1'b0};
      @(posedge clk); sb_set <= 1'b0;
      @(posedge clk); sb_wr <= 1'b1; sb_data <= v[7:0];
      @(posedge clk); sb_data <= v[15:8];
      @(posedge clk); sb_wr <= 1'b0;
      @(posedge clk);
    end
  endtask

  //  A run of samples into one lane, one address for the whole burst.
  task lane_fill(input ln, input [9:0] off, input integer n,
                 input [15:0] first);
    integer j;
    begin
      @(posedge clk); sb_set <= 1'b1; sb_addr <= {ln, off, 1'b0};
      @(posedge clk); sb_set <= 1'b0;
      for (j = 0; j < n; j = j + 1) begin
        @(posedge clk); sb_wr <= 1'b1; sb_data <= (first + j[15:0]) & 16'h00FF;
        @(posedge clk); sb_data <= ((first + j[15:0]) >> 8) & 16'h00FF;
      end
      @(posedge clk); sb_wr <= 1'b0;
      @(posedge clk);
    end
  endtask

  // ---- the copy engine's port, driven by hand to exercise the arbiter ----
  reg         e_req = 0;
  reg  [23:0] e_addr = 0;
  wire        e_ack;
  wire [15:0] e_rdata;
  integer     e_served = 0;
  always @(posedge clk) if (e_ack) e_served = e_served + 1;

  wire e_active, eng_rom_we_n, aborts;
  wire        ARB_REQ, ARB_WE, ARB_ACK;
  wire [23:0] ARB_ADDR;
  wire [15:0] ARB_WDATA, ARB_RDATA;

  hx_psram_arb arb (
    .clk(clk),
    .r0_req(e_req), .r0_we(1'b0), .r0_addr(e_addr), .r0_wdata(16'd0),
    .r0_ack(e_ack), .r0_rdata(e_rdata),
    .r1_req(FILL_REQ), .r1_we(FILL_WE), .r1_addr(FILL_ADDR),
    .r1_wdata(FILL_WDATA), .r1_ack(FILL_ACK), .r1_rdata(FILL_RDATA),
    .p_req(ARB_REQ), .p_we(ARB_WE), .p_addr(ARB_ADDR), .p_wdata(ARB_WDATA),
    .p_ack(ARB_ACK), .p_rdata(ARB_RDATA), .p_active(e_active)
  );

  reg  sd_dma = 0;                          // the SD DMA seizing the bus
  wire [15:0] eng_rom_dout;
  wire [15:0] ROM_DATA;

  hx_eng_psram #(.CYCLE_LEN(4'd7)) eng_psram (
    .clk(clk), .slot(1'b1), .blocked(sd_dma), .aborts_o(aborts),
    .req(ARB_REQ), .we(ARB_WE), .wdata(ARB_WDATA), .rdata(ARB_RDATA),
    .ack(ARB_ACK), .active(e_active),
    .rom_data_in(ROM_DATA), .rom_data_out(eng_rom_dout), .rom_we_n(eng_rom_we_n)
  );

  // ---- the two PSRAM chips, as hx_eng_psram_tb models them ----
  wire [21:0] ROM_ADDR = e_active ? ARB_ADDR[23:2] : 22'd0;
  wire        ROM_ADDR22 = e_active ? ARB_ADDR[1] : 1'b0;
  wire        ROM_WE  = e_active ? eng_rom_we_n : 1'b1;
  wire        ROM_1CE = ROM_ADDR22;
  wire        ROM_2CE = ~ROM_ADDR22;
  wire        drive   = e_active & ARB_WE;
  wire        ROM_OE  = drive;
  assign ROM_DATA = drive ? eng_rom_dout : 16'bZ;

  reg [15:0] chip0 [0:65535];
  reg [15:0] chip1 [0:65535];
  assign ROM_DATA = (ROM_OE | ~ROM_WE) ? 16'bZ
                  : (~ROM_1CE) ? chip0[ROM_ADDR[15:0]]
                  : (~ROM_2CE) ? chip1[ROM_ADDR[15:0]] : 16'bZ;

  // a 16-bit sample at sample index k of a span whose byte address is base
  task psram_sample(input [23:0] base, input integer k, input [15:0] v);
    reg [23:0] p;
    begin
      p = base + k*2;
      if (p[1]) chip1[p[23:2]] = {v[7:0], v[15:8]};
      else      chip0[p[23:2]] = {v[7:0], v[15:8]};
    end
  endtask

  // ---- register access ----
  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr_q = a; din = d; wr_end = 1;
      @(negedge clk); wr_end = 0;
    end
  endtask
  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr_q = a; #1; d = aud_dout;
    end
  endtask

  reg failfast = 1'b0;
  initial failfast = $test$plusargs("failfast");

  task check(input [511:0] what, input integer got, input integer want);
    begin
      if (got !== want) begin
        $display("FAIL %0s: got %0d want %0d", what, got, want);
        fails = fails + 1;
        //  A negative control only has to FAIL; once it has, simulating the
        //  rest of the bench tells nobody anything. Without this a mutant
        //  caught by the first check still ran all 3,100 frames, which is
        //  what made a full sweep take hours: the cost of a control was the
        //  whole bench regardless of where it was caught. The directed run
        //  does not pass +failfast, so it still reports every failure at
        //  once, which is what you want when something real breaks.
        if (failfast) begin
          $display("%0s FAIL: %0d", "AUDIO TB", fails);
          $finish;
        end
      end else $display("  ok  %0s = %0d", what, got);
    end
  endtask

  // ---- set a channel up: step 1.0, linear, unity volume and pan ----
  task setup_ch(input [3:0] ch, input [23:0] base, input [23:0] len,
                input [7:0] panl, input [7:0] panr);
    begin
      wr(24'h003C41, {4'd0, ch});
      wr(24'h003C30, base[7:0]);   wr(24'h003C31, base[15:8]);  wr(24'h003C32, base[23:16]);
      wr(24'h003C33, len[7:0]);    wr(24'h003C34, len[15:8]);   wr(24'h003C35, len[23:16]);
      wr(24'h003C36, 8'h00); wr(24'h003C37, 8'h00);             // step fraction 0
      wr(24'h003C38, 8'h00); wr(24'h003C39, 8'h00);
      wr(24'h003C3A, 8'h01);                                    // step integer 1 -> exactly 1.0
      wr(24'h003C3B, 8'hFF);                                    // volume, unity
      wr(24'h003C3C, panl); wr(24'h003C3D, panr);
      wr(24'h003C3E, 8'h00);                                    // linear, not muted
    end
  endtask

  // run one mixer frame and return the output it produced
  task run_frame(output signed [15:0] gl, output signed [15:0] gr);
    begin
      @(negedge clk); sample_req = 1;
      @(negedge clk); sample_req = 0;
      repeat (2040) @(posedge clk);
      gl = MIX_L; gr = MIX_R;
      frame = frame + 1;
    end
  endtask

  reg [15:0] q0v, q1v;
  reg signed [15:0] gl, gr;
  reg [7:0] v, v2;
  reg [15:0] expect_s;
  integer a_fill;

  // Start a voice and run frames until it is audible. The start is deferred
  // in hardware until the queue has samples, so how many frames that takes is
  // part of what is under test: more than a few is a failure.
  task start_sync;
    integer w;
    begin
      wr(24'h003C3F, 8'h01);
      w = 0; gl = 0; gr = 0;
      while (w < 8 && gl === 0 && gr === 0) begin
        run_frame(gl, gr);
        w = w + 1;
      end
      if (w >= 8) begin
        $display("FAIL a voice was not audible within 8 frames of its start");
        fails = fails + 1;
      end
    end
  endtask

  integer k, bad, u0, u1, a0;

  //  The chip model is 64K words per chip, so a span has to sit inside the
  //  first 256 KB of the address space. BASE_B is odd in bit 1 so the two
  //  spans land on different chips.
  localparam [23:0] BASE_A = 24'h001000;
  localparam [23:0] BASE_B = 24'h021002;

  initial begin
    for (k = 0; k < 65536; k = k + 1) begin chip0[k] = 16'h0000; chip1[k] = 16'h0000; end
    // two ramps, distinct enough that a channel mix-up is obvious
    for (k = 0; k < 4000; k = k + 1) psram_sample(BASE_A, k, k[15:0] + 16'd1);
    for (k = 0; k < 4000; k = k + 1) psram_sample(BASE_B, k, -(k[15:0] + 16'd1));

    repeat (40) @(posedge clk);

    // ---- 1. the registers read back ----
    wr(24'h003C41, 8'd5);
    wr(24'h003C30, 8'hAA); wr(24'h003C31, 8'hBB); wr(24'h003C32, 8'hCC);
    rd(24'h003C30, v);  check("src low",  v, 8'hAA);
    rd(24'h003C32, v);  check("src high", v, 8'hCC);
    wr(24'h003C40, 8'h01);
    rd(24'h003C40, v);  check("ctrl", v, 8'h01);
    check("mix_en follows ctrl bit 0", MIX_EN, 1);
    wr(24'h003C42, 8'h00);                     // no headroom shift for the test

    // ---- 2. one channel, exactly one source sample per frame ----
    setup_ch(4'd2, BASE_A, 24'd300, 8'hFF, 8'hFF);
    start_sync;                                // start, and wait for sound
    rd(24'h003C48, v); check("playing mask low", v[2], 1);
    bad = 0;
    if (gl !== 16'sd1) begin
      $display("FAIL first audible frame: got %0d want 1", gl);
      bad = bad + 1;
    end
    for (k = 1; k < 300; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong, one channel", bad, 0);
    rd(24'h003C44, v); rd(24'h003C45, v2);
    check("underruns after 300 frames", {v2, v}, 0);

    // ---- 3. past the end of the span it goes quiet and stays quiet ----
    for (k = 0; k < 8; k = k + 1) run_frame(gl, gr);
    check("silent past the end", gl, 0);

    // ---- 3a. a chain plays its segments back to back ----
    //  A streamed voice is a head from PSRAM then a ring the ARM fills, and
    //  this is the seam that joins them. Tested with two LINEAR segments so
    //  the expected output is exact: BASE_A ascends and BASE_B descends, so
    //  a sample from the wrong segment, a repeated sample or a dropped one
    //  at the seam all show up as a wrong number rather than as a glitch
    //  somebody has to hear.
    //
    //  Segment 1 is committed first, because the trigger that commits
    //  segment 0 also starts playback.
    wr(24'h003C41, 8'h16);                   // channel 6, segment 1
    wr(24'h003C30, BASE_B[7:0]);  wr(24'h003C31, BASE_B[15:8]);
    wr(24'h003C32, BASE_B[23:16]);
    wr(24'h003C33, 8'd40); wr(24'h003C34, 8'h00); wr(24'h003C35, 8'h00);
    wr(24'h003C3E, 8'h00);                   // the last segment: no MORE
    wr(24'h003C3F, 8'h02);                   // commit only, do not start

    setup_ch(4'd6, BASE_A, 24'd40, 8'hFF, 8'hFF);   // selects channel 6, segment 0
    wr(24'h003C3E, 8'h20);                   // MORE: another segment follows
    start_sync;

    bad = 0;
    if (gl !== 16'sd1) begin
      $display("FAIL chain first frame: got %0d want 1", gl);
      bad = bad + 1;
    end
    for (k = 1; k < 40; k = k + 1) begin     // the rest of segment 0
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL chain seg0 frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    for (k = 0; k < 40; k = k + 1) begin     // segment 1, the descending ramp
      run_frame(gl, gr);
      expect_s = -(k[15:0] + 16'd1);
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL chain seg1 frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("a chain plays both segments with no gap at the seam", bad, 0);

    //  And the voice ends when the LAST segment ends, not the first.
    repeat (20) run_frame(gl, gr);
    rd(24'h003C48, v);
    check("a chain releases only after its last segment", v[6], 0);

    // ---- 3a2. an intro hands over to a resident loop, seamlessly ----
    //  The shape a piece of music wants when it lives in PSRAM: an intro
    //  played once, then a body that repeats for ever. The body length is
    //  deliberately 37 -- not a power of two, and not a multiple of
    //  anything -- because a musical loop is whatever length the composer
    //  wrote, and the masked wrap a streamed ring uses could not do this.
    //
    //  Both joins are checked sample by sample: intro to body, and body
    //  back to its own start. A skipped or repeated sample at either is a
    //  click the player hears once a loop, for ever.
    wr(24'h003C41, 8'h19);                   // channel 9, segment 1
    wr(24'h003C30, BASE_B[7:0]);  wr(24'h003C31, BASE_B[15:8]);
    wr(24'h003C32, BASE_B[23:16]);
    wr(24'h003C33, 8'd37); wr(24'h003C34, 8'h00); wr(24'h003C35, 8'h00);
    wr(24'h003C3E, 8'h40);                   // LOOP: wraps by comparison
    wr(24'h003C3F, 8'h02);                   // commit only

    setup_ch(4'd9, BASE_A, 24'd20, 8'hFF, 8'hFF);   // the intro
    wr(24'h003C3E, 8'h20);                   // MORE: the body follows
    start_sync;

    bad = 0;
    if (gl !== 16'sd1) begin
      $display("FAIL loop intro first frame: got %0d want 1", gl); bad = bad + 1;
    end
    for (k = 1; k < 20; k = k + 1) begin     // the rest of the intro
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL loop intro %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    for (k = 0; k < 37*3; k = k + 1) begin   // three times round the body
      run_frame(gl, gr);
      expect_s = -((k % 37) + 16'd1);
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL loop body %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("an intro hands over to a resident loop with no seam", bad, 0);
    rd(24'h003C49, v);
    check("a resident loop does not release itself", v[1], 1);
    wr(24'h003C41, 8'd9); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3a3. the ARM can read how far the FILLER has got ----
    //  The arbiter on the ARM decides which ring to top up by comparing what
    //  it has written against what the core has taken, so it needs the
    //  core's source position.
    //
    //  This is the FILLER's position, not the playback position, and the
    //  difference is the point. The filler runs ahead to keep the queue
    //  full, so after 100 rendered frames it has fetched about 614 samples:
    //  the 100 played plus the ~512 sitting in the queue. That lead is
    //  exactly what the ARM wants, because what it must not overwrite is
    //  whatever the filler has not collected yet -- not what the listener
    //  has not heard yet. Anything wanting a playback cursor, subtitles for
    //  instance, needs the mixer's position instead, which this is not.
    //
    //  Bounded rather than exact: at least what has been played, at most
    //  that plus the queue. A readout stuck at zero would convince the
    //  arbiter nothing is ever consumed and stop it refilling at all.
    setup_ch(4'd10, BASE_A, 24'd2000, 8'hFF, 8'hFF);
    start_sync;
    repeat (99) run_frame(gl, gr);           // 100 samples rendered
    wr(24'h003C41, 8'd10);
    //  Wait for the filler to pass this channel, as the ARM must.
    v = 0;
    while (v[0] !== 1'b1) begin rd(24'h003C63, v); end
    rd(24'h003C60, v);  rd(24'h003C61, v2);
    check("the filler position leads playback by no more than the queue",
          ({v2, v} >= 16'd100) && ({v2, v} <= 16'd100 + 16'd544), 1);

    //  A channel that has never played must read zero, not whatever the
    //  previously selected one happened to hold.
    //  Selecting a channel must invalidate the readout at once, or a read
    //  landing before the filler passes gets the PREVIOUS channel's count --
    //  and a count that reads high makes a refill look unnecessary, which
    //  starves the stream.
    //
    //  Observed on the PLAYING channel, with the filler frozen. An idle
    //  channel cannot show it: validating one needs no filler pass at all,
    //  because zero is the right answer for a stopped channel whatever the
    //  filler is doing, so the idle path revalidates immediately. A playing
    //  channel has to reach F_POS, which needs a refill window, so closing
    //  the window holds the readout invalid for as long as we like.
    yield = 0;
    wr(24'h003C41, 8'd10);
    rd(24'h003C63, v);
    check("selecting a channel invalidates the readout", v[0], 0);
    yield = 1;

    //  And an idle channel reads zero rather than whatever the previously
    //  selected one held.
    wr(24'h003C41, 8'd11);
    v = 0;
    while (v[0] !== 1'b1) begin rd(24'h003C63, v); end
    rd(24'h003C60, v);  rd(24'h003C61, v2);
    check("an idle channel reads zero", {v2, v}, 0);
    wr(24'h003C41, 8'd10); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    //  ---- the read position is an offset into the CURRENT segment ----
    //  r_rdpos is f_pos - f_del, where f_del is this visit's copy of
    //  fd_ram[fch]: the base of the segment being filled. Every check above
    //  uses a single-segment voice, where that base is zero -- so they would
    //  all pass just as well with the subtraction deleted. Seeing it needs a
    //  voice with a seam in it.
    //
    //  Which is why this exists. The negative control for the subtraction
    //  was pointed at an implementation that no longer existed, so it never
    //  applied; and run-tb.sh's check for a mutant that fails to apply was
    //  itself broken (cmp is not installed in this MSYS2, so `cmp -s` came
    //  back "command not found" -- non-zero, read as "the files differ").
    //  Two failures in series, and the net effect was a control that had
    //  tested nothing for as long as both were true.
    //
    //  Segment 0 is 1,000 samples, so after the seam the base is 1,001.
    //  1,200 frames puts PLAYBACK itself 200 samples into segment 1, so the
    //  seam is certainly crossed rather than merely probably: the filler
    //  leads playback by at most the queue plus a little (544), so the fill
    //  position is somewhere in 1,200..1,744 and the offset must be
    //  199..743. Without the subtraction it reads the absolute 1,200+, so a
    //  bound of 1,000 separates them with ~250 samples to spare either way.
    wr(24'h003C41, 8'h1C);                   // channel 12, segment 1
    wr(24'h003C30, BASE_B[7:0]);  wr(24'h003C31, BASE_B[15:8]);
    wr(24'h003C32, BASE_B[23:16]);
    wr(24'h003C33, 8'hD0); wr(24'h003C34, 8'h07); wr(24'h003C35, 8'h00);  // 2000
    wr(24'h003C3E, 8'h00);                   // the last segment: no MORE
    wr(24'h003C3F, 8'h02);                   // commit only, do not start

    setup_ch(4'd12, BASE_A, 24'd1000, 8'hFF, 8'hFF);
    wr(24'h003C3E, 8'h20);                   // MORE: segment 1 follows
    start_sync;
    repeat (1200) run_frame(gl, gr);

    wr(24'h003C41, 8'd12);
    v = 0;
    while (v[0] !== 1'b1) begin rd(24'h003C63, v); end
    rd(24'h003C60, v);  rd(24'h003C61, v2);
    check("the read position is an offset into the current segment",
          {v2, v} < 16'd1000, 1);
    wr(24'h003C41, 8'd12); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3b. a ring segment never ends ----
    //  The ARM keeps a ring filled and the voice plays out of it until the
    //  game stops it. A ring that behaved like a linear span would release
    //  itself after one lap, which is a music track that stops on its own.
    //  A ring's size must be a power of two: the wrap is a mask, which is
    //  what lets the offset keep counting absolute samples for the underrun
    //  guard instead of being rewound every lap.
    setup_ch(4'd7, BASE_A, 24'd32, 8'hFF, 8'hFF);
    wr(24'h003C3E, 8'h10);                   // ring, no MORE
    start_sync;
    bad = 0;
    for (k = 1; k < 96; k = k + 1) begin     // three laps of a 32-sample ring
      run_frame(gl, gr);
      expect_s = (k % 32) + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL ring frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("a ring wraps and keeps playing", bad, 0);
    rd(24'h003C48, v);
    check("a ring does not release itself", v[7], 1);
    wr(24'h003C41, 8'd7); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3c. a starved ring is still a ring ----
    //  In normal running the wrap keeps a ring's offset below its length,
    //  so the guard that stops a ring ever being marked finished looks
    //  redundant -- and a test of a healthy ring passes with it removed.
    //  It earns its keep only here: a refill window that stays shut lets
    //  the mixer run on, and the catch-up then moves the offset past the
    //  length in one jump. Without the guard the voice is marked finished
    //  and released, which is a music stream that stops on a lag frame.
    setup_ch(4'd8, BASE_A, 24'd32, 8'hFF, 8'hFF);
    wr(24'h003C3E, 8'h10);                   // ring
    start_sync;
    yield = 0;                               // starve it; the mixer runs on
    repeat (200) run_frame(gl, gr);
    yield = 1;
    repeat (40) run_frame(gl, gr);           // let the filler catch up
    rd(24'h003C49, v);
    check("a starved ring is still playing", v[0], 1);
    wr(24'h003C41, 8'd8); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3d. the underrun guard ----
    //  A ring is only as good as the ARM keeping it filled. If the ARM
    //  stalls and nothing stops the filler, the voice does not go quiet --
    //  it reads on round the ring and replays the last few seconds of the
    //  same track, which sounds like a stutter rather than like a fault and
    //  is very hard to diagnose from the sofa. The guard makes a stalled
    //  writer produce silence and count underruns instead.
    setup_ch(4'd1, BASE_A, 24'd32, 8'hFF, 8'hFF);
    wr(24'h003C3E, 8'h10);                   // ring
    wr(24'h003C41, 8'd1);
    wr(24'h003C5A, 8'd64); wr(24'h003C5B, 8'h00); wr(24'h003C5C, 8'h00);
    start_sync;                              // 64 samples are available
    repeat (40) run_frame(gl, gr);
    rd(24'h003C48, v);
    check("a guarded ring plays what the writer has written", v[1], 1);

    //  Past the guard: the filler must stop, so the queue drains and the
    //  voice goes silent. Not stale audio, and not a channel that quietly
    //  releases itself either -- the stream is still live, just starved.
    u0 = 0;
    repeat (200) run_frame(gl, gr);
    rd(24'h003C44, v); rd(24'h003C45, v2); u0 = {v2[7:0], v[7:0]};
    check("silence once the filler reaches the guard", gl, 0);
    check("underruns counted while the writer is stalled", (u0 != 0), 1);
    rd(24'h003C48, v);
    check("a starved guarded ring is still playing", v[1], 1);

    //  The writer catches up and the voice comes back on its own.
    wr(24'h003C41, 8'd1);
    wr(24'h003C5A, 8'h00); wr(24'h003C5B, 8'h10); wr(24'h003C5C, 8'h00);
    repeat (30) run_frame(gl, gr);
    check("it comes back when the writer does", (gl != 0), 1);
    wr(24'h003C41, 8'd1); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3e. the guard is a distance, and here is why that matters ----
    //  Both counters wrap at 24 bits. A guard that reads numerically far
    //  ahead of the read position -- more than half the range -- has in
    //  fact wrapped and is BEHIND it, because no ring is eight million
    //  samples deep. A plain "greater than" reads that as "plenty
    //  available" and unblocks the filler at exactly the moment it should
    //  block, once per wrap for as long as the track plays.
    setup_ch(4'd2, BASE_A, 24'd32, 8'hFF, 8'hFF);
    wr(24'h003C3E, 8'h10);                   // ring
    wr(24'h003C41, 8'd2);
    wr(24'h003C5A, 8'd64); wr(24'h003C5B, 8'h00); wr(24'h003C5C, 8'h00);
    start_sync;
    repeat (20) run_frame(gl, gr);
    check("a guarded ring is audible before the wrap", (gl != 0), 1);

    wr(24'h003C41, 8'd2);                    // a guard 2^23 + a bit ahead
    wr(24'h003C5A, 8'h00); wr(24'h003C5B, 8'h01); wr(24'h003C5C, 8'h80);
    repeat (200) run_frame(gl, gr);
    check("a wrapped guard reads as behind, not as plenty", gl, 0);
    wr(24'h003C41, 8'd2); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3f. a voice plays out of a stream lane -----------------------
    //  The T9 rework: a streamed voice reads block RAM the ARM fills over
    //  SPI, with PSRAM out of the path entirely. Flags are BRAM|RING and
    //  the segment's src carries the LANE rather than an address, because
    //  a lane has no address -- it is the address.
    //
    //  The length is 1,024 so f_ringmask is 1,023, which is what makes the
    //  offset wrap inside the lane.
    //
    //  A descending ramp, because BASE_A ascends: if the filler were still
    //  reading PSRAM, or reading the wrong lane, the numbers would rise.
    for (k = 0; k < 64; k = k + 1) lane_write(1'b0, k[9:0], -(k[15:0] + 16'd1));

    wr(24'h003C3F, 8'h00);                     // stop whatever was playing
    a_fill = fill_reqs;
    setup_ch(4'd8, 24'd0, 24'd1024, 8'hFF, 8'hFF);   // src = lane 0
    wr(24'h003C3E, 8'h90);                     // BRAM | RING
    start_sync;

    bad = 0;
    if (gl !== -16'sd1) begin
      $display("FAIL lane first frame: got %0d want -1", gl);
      bad = bad + 1;
    end
    for (k = 1; k < 64; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = -(k[15:0] + 16'd1);
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL lane frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("a voice plays the samples written into a stream lane", bad, 0);

    //  And it did it without ever asking PSRAM. Counted at the request
    //  line, because HX_MIX_REQS counts hungry visits for either source
    //  and so cannot tell a lane fetch from a PSRAM one.
    //
    //  Measured from BEFORE the voice started: the 64 frames above are the
    //  window in which a wrongly-gated request would appear, so sampling
    //  after them would miss exactly the thing being tested.
    check("a lane voice raises no PSRAM request at all", fill_reqs - a_fill, 0);

    //  ---- a starved lane voice must RECOVER, not deadlock --------------
    //  This is the cart bug, and nothing above could have caught it: every
    //  lane test so far keeps the filler fed, and the fault only appears
    //  after the mixer has outrun it once.
    //
    //  The catch-up in F_SYNC drags f_off to the mixer's position, which for
    //  a file means "skip what we missed" but for a lane means "go to or
    //  past the write pointer". f_wahead then reads false for ever, so the
    //  filler stops; and str_rdpos still holds the last FETCHED offset, so
    //  the ARM sees lane_wr - rdpos as a full lane and stops writing too.
    //  One starve, permanent silence.
    //
    //  Starve it the way frame 545 does, then feed it and insist it comes
    //  back. The recovery, not the glitch, is what is being tested.
    yield = 0;
    repeat (40) run_frame(gl, gr);             // mixer runs past the filler
    yield = 1;

    //  Check the overshoot BEFORE refilling. This is the half the refill
    //  below hides: topping the lane up moves the write pointer past the
    //  overshot offset, so the filler recovers on its own and the resume
    //  check passes with or without the clamp -- which a mutation run is
    //  how I found out, not by reading the PASS.
    //
    //  A lane's read head may never be past its write pointer. If it is,
    //  the ARM's lane_wr - rdpos underflows, room reads zero and it stops
    //  writing for good, which is the other half of the cart deadlock.
    check("a starved lane's read head is not past its write pointer",
          (STR_WR0 - f_off_probe) < 24'h800000, 1);

    lane_fill(1'b0, 10'd0, 64, 16'h0100);             // fresh samples

    //  Counted with ACCESSES, not FILL_REQ. FILL_REQ is the PSRAM request
    //  line and a BRAM segment never raises it -- which the check two above
    //  this one exists to prove -- so measuring the recovery with it would
    //  read zero whether the filler recovered or not. ACCESSES counts a
    //  fetch that actually landed, from either source, and the F_DEC clamp
    //  does not touch it.
    rd(24'h003C46, v); a_fill = v;
    rd(24'h003C47, v); a_fill = a_fill | (v << 8);
    repeat (40) run_frame(gl, gr);
    rd(24'h003C46, v); k = v;
    rd(24'h003C47, v); k = k | (v << 8);

    //  An end-to-end sanity check, and NOT a control on the clamp: it
    //  passes with the clamp removed, because the refill above moves the
    //  write pointer past the overshot offset and the filler then recovers
    //  unaided. Measured, not assumed -- a mutation run is what showed it.
    //  It stays because it would still catch the lane path breaking
    //  outright, which the two distance checks either side of it would not.
    if (k == a_fill)
      $display("FAIL starved lane never fetched again (the lane path is dead)");
    check("a starved lane voice resumes fetching once refilled",
          k != a_fill, 1);

    //  And the published read position must follow f_off wherever it moves,
    //  or the ARM's room calculation stays stale and it stops writing even
    //  though the filler is willing -- the other half of the same deadlock.
    check("and its published read position tracks the filler",
          STR_RD0 == (f_off_probe), 1);

    //  ---- a lane may be used as a ring SMALLER than the lane ----
    //  The offset is f_rdoff, the ring-masked offset, not simply the low
    //  ten bits of f_off -- and for a full 1,024-sample lane those are the
    //  same number, so nothing above would notice the difference. A
    //  512-sample ring inside the lane separates them: it must wrap at
    //  512 and read sample 0 again, where the low-bits version would run
    //  on to 512 and read whatever is there.
    //  On LANE 0, not lane 1. With two lanes, section 3g below needs one
    //  that has never been written -- the unwritten-lane case is the one an
    //  unarmed guard used to get wrong -- so the sub-lane ring cannot have
    //  lane 1 without destroying that premise. Lane 0 already holds 3f's
    //  samples and 3f has finished with it, so rewriting its offsets is
    //  free.
    for (k = 0; k < 8; k = k + 1) lane_write(1'b0, k[9:0], 16'h0200 + k[15:0]);
    for (k = 0; k < 8; k = k + 1) lane_write(1'b0, 10'd512 + k[9:0], 16'h0900 + k[15:0]);
    //  Fill the rest so the write pointer is well past the wrap.
    for (k = 8; k < 520; k = k + 1) lane_write(1'b0, k[9:0], 16'h0700);

    wr(24'h003C41, 8'd11);
    wr(24'h003C30, 8'd0); wr(24'h003C31, 8'h00); wr(24'h003C32, 8'h00);  // lane 0
    wr(24'h003C33, 8'h00); wr(24'h003C34, 8'h02); wr(24'h003C35, 8'h00);  // 512
    wr(24'h003C36, 8'h00); wr(24'h003C37, 8'h00);
    wr(24'h003C38, 8'h00); wr(24'h003C39, 8'h00); wr(24'h003C3A, 8'h01);
    wr(24'h003C3B, 8'hFF); wr(24'h003C3C, 8'hFF); wr(24'h003C3D, 8'hFF);
    wr(24'h003C3E, 8'h90);                     // BRAM | RING, 512 long
    start_sync;
    //  512 samples in, the ring wraps and sample 0 comes round again.
    repeat (511) run_frame(gl, gr);
    run_frame(gl, gr);
    check("a sub-lane ring wraps at its own length", gl, 16'h0200);
    wr(24'h003C41, 8'd11); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    wr(24'h003C41, 8'd8); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3g. the hardware write pointer bounds the lane ---------------
    //  What replaces the underrun guard. The old one was a number the ARM
    //  published through the 65816, which could tear, lag, or come up
    //  holding whatever was in snescmd BRAM -- three separate cart bugs.
    //  The lane's write pointer is a by-product of writing, in the
    //  filler's own clock domain, so there is nothing to publish.
    //
    //  Crucially an UNWRITTEN lane must read as empty. The guard's
    //  equivalent case read as *willing*, because an unarmed guard meant
    //  "no limit" -- and a voice started on an empty ring would then play
    //  whatever the RAM happened to hold.
    //  Measured with the ACCESS counter, not the read position. rdpos is
    //  f_pos - f_del, and the catch-up pins f_pos to the drain whenever a
    //  channel starves -- which is precisely the condition under test, so
    //  rdpos runs ahead of what was actually fetched and says nothing
    //  about it. Accesses count fetches that really happened.
    //
    //  And no start_sync here: this voice is MEANT to be silent, so
    //  waiting for it to become audible would fail by design.
    setup_ch(4'd9, 24'd1, 24'd1024, 8'hFF, 8'hFF);   // src = lane 1, nothing in it
    wr(24'h003C3E, 8'h90);
    wr(24'h003C3F, 8'h01);                     // trigger, and expect silence
    rd(24'h003C46, v); rd(24'h003C47, v2);
    a0 = {v2, v};
    repeat (20) run_frame(gl, gr);
    check("an unwritten lane plays silence, not stale RAM", gl, 0);
    rd(24'h003C46, v); rd(24'h003C47, v2);
    check("and the filler fetched nothing from it", {v2, v} - a0, 0);

    //  Four samples in. It must fetch exactly those four and then stop,
    //  rather than running on past the pointer into whatever the lane
    //  holds -- which is the case an unarmed guard used to get wrong by
    //  reading as "no limit".
    for (k = 0; k < 4; k = k + 1) lane_write(1'b1, k[9:0], 16'h0100 + k[15:0]);
    repeat (20) run_frame(gl, gr);
    rd(24'h003C46, v); rd(24'h003C47, v2);
    check("it then fetched exactly the four written", {v2, v} - a0, 4);

    repeat (20) run_frame(gl, gr);
    rd(24'h003C46, v); rd(24'h003C47, v2);
    check("and stopped at the write pointer", {v2, v} - a0, 4);

    wr(24'h003C41, 8'd9); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 3h. a PSRAM head hands over to a stream lane -----------------
    //  The shape every streamed voice actually has: segment 0 is the
    //  primed head in PSRAM, covering the ARM's cold start, and segment 1
    //  is the lane. The source is chosen PER SEGMENT, so this crosses on
    //  the same chain logic a resident chain uses and needs no special
    //  case -- which is the claim being tested.
    //
    //  BASE_A ascends and the lane descends, so a sample from the wrong
    //  side of the seam is a different sign and not merely a different
    //  number.
    //  Lane 1, deliberately not lane 0: a filler that hard-wired the lane
    //  to zero would pass every test that only ever used lane 0, which is
    //  exactly the vacuous control this suite has been caught by twice.
    for (k = 0; k < 64; k = k + 1) lane_write(1'b1, k[9:0], -(k[15:0] + 16'd100));

    wr(24'h003C41, 8'h1A);                     // channel 10, segment 1
    wr(24'h003C30, 8'd1); wr(24'h003C31, 8'h00); wr(24'h003C32, 8'h00);  // lane 1
    wr(24'h003C33, 8'h00); wr(24'h003C34, 8'h04); wr(24'h003C35, 8'h00);  // 1024
    wr(24'h003C3E, 8'h90);                     // BRAM | RING, no MORE
    wr(24'h003C3F, 8'h02);                     // commit only

    setup_ch(4'd10, BASE_A, 24'd8, 8'hFF, 8'hFF);    // an 8-sample head
    wr(24'h003C3E, 8'h20);                     // MORE: the lane follows
    start_sync;

    bad = 0;
    if (gl !== 16'sd1) begin
      $display("FAIL head first frame: got %0d want 1", gl);
      bad = bad + 1;
    end
    for (k = 1; k < 8; k = k + 1) begin        // the rest of the head
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL head frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    for (k = 0; k < 32; k = k + 1) begin       // across the seam, into the lane
      run_frame(gl, gr);
      expect_s = -(k[15:0] + 16'd100);
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL body frame %0d: got %0d want %0d",
                              k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("a PSRAM head hands over to a stream lane with no seam", bad, 0);

    wr(24'h003C41, 8'd10); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 4. the queue wraps: 512 samples deep, played well past that ----
    wr(24'h003C3F, 8'h00);                     // stop
    setup_ch(4'd3, BASE_A, 24'd1200, 8'hFF, 8'hFF);
    start_sync;
    //  A DELTA, not the absolute count. The underrun counter is cumulative,
    //  and the tests above deliberately starve a ring and stall a writer, so
    //  reading it absolutely made this section quietly depend on running
    //  before those -- it passed by position rather than by property. What
    //  it means is "no underruns DURING the wrap", which is this.
    rd(24'h003C44, v); rd(24'h003C45, v2); u0 = {v2[7:0], v[7:0]};
    bad = 0;
    if (gl !== 16'sd1) begin bad = bad + 1; $display("FAIL wrap start: %0d", gl); end
    for (k = 1; k < 1200; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL wrap frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong across queue wraps", bad, 0);
    rd(24'h003C44, v); rd(24'h003C45, v2); u1 = {v2[7:0], v[7:0]};
    check("underruns across wraps", u1 - u0, 0);
    wr(24'h003C3F, 8'h00);

    // ---- 5. pan: a channel panned hard reaches only that side ----
    setup_ch(4'd4, BASE_A, 24'd200, 8'hFF, 8'h00);   // left only
    start_sync;
    bad = 0;
    for (k = 1; k < 60; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s) || gr !== 16'sd0) begin
        if (bad < 5) $display("FAIL left-panned frame %0d: L %0d R %0d want %0d / 0",
                              k, gl, gr, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong, panned hard left", bad, 0);
    wr(24'h003C3F, 8'h00);

    setup_ch(4'd5, BASE_B, 24'd200, 8'h00, 8'hFF);   // right only, falling ramp
    start_sync;
    bad = 0;
    for (k = 1; k < 60; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gr !== -$signed(expect_s) || gl !== 16'sd0) begin
        if (bad < 5) $display("FAIL right-panned frame %0d: L %0d R %0d want 0 / %0d",
                              k, gl, gr, -$signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong, panned hard right", bad, 0);
    wr(24'h003C3F, 8'h00);

    // ---- 5b. two channels on the same source sum ----
    setup_ch(4'd10, BASE_A, 24'd200, 8'hFF, 8'hFF);
    wr(24'h003C3F, 8'h01);
    setup_ch(4'd11, BASE_A, 24'd200, 8'hFF, 8'hFF);
    start_sync;
    repeat (2) run_frame(gl, gr);
    bad = 0;
    for (k = 0; k < 40; k = k + 1) begin
      run_frame(gl, gr);
      if (gl !== gr || gl === 16'sd0) begin
        if (bad < 3) $display("FAIL summed frame %0d: L %0d R %0d", k, gl, gr);
        bad = bad + 1;
      end
    end
    check("frames wrong with two channels summed", bad, 0);
    wr(24'h003C41, 8'd10); wr(24'h003C3F, 8'h00);
    wr(24'h003C41, 8'd11); wr(24'h003C3F, 8'h00);

    // ---- 5c. channel 0 has a 1,024-sample queue, and must wrap it too ----
    setup_ch(4'd0, BASE_A, 24'd1300, 8'hFF, 8'hFF);
    start_sync;
    bad = 0;
    for (k = 1; k < 1300; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL deep-queue frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong on the deep queue of channel 0", bad, 0);
    rd(24'h003C44, u0); rd(24'h003C45, v2);
    wr(24'h003C3F, 8'h00);

    // ---- 6. a narrow refill window, as a lagging frame gives ----
    //  yield open for 3,000 of every 16,000 cycles: less than a fifth of the
    //  time, and the queue has to carry the rest.
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    setup_ch(4'd6, BASE_A, 24'd600, 8'hFF, 8'hFF);
    start_sync;
    bad = 0;
    fork
      begin : windowed
        for (k = 1; k < 600; k = k + 1) begin
          run_frame(gl, gr);
          expect_s = k[15:0] + 16'd1;
          if (gl !== $signed(expect_s)) begin
            if (bad < 5) $display("FAIL windowed frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
            bad = bad + 1;
          end
        end
      end
      begin : window_gate
        while (1) begin
          yield = 0; repeat (13000) @(posedge clk);
          yield = 1; repeat (3000)  @(posedge clk);
        end
      end
    join_any
    disable window_gate;
    disable windowed;
    yield = 1;
    check("frames wrong with a narrow refill window", bad, 0);
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("underruns with a narrow refill window", u1 - u0, 0);
    wr(24'h003C3F, 8'h00);

    // ---- 7. the copy engine shares the port ----
    rd(24'h003C46, a0); rd(24'h003C47, v2); a0 = {v2[7:0], a0[7:0]};
    setup_ch(4'd7, BASE_A, 24'd200, 8'hFF, 8'hFF);
    e_addr = BASE_B; e_req = 1;               // the engine asks, continuously
    start_sync;
    bad = 0;
    for (k = 1; k < 120; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gl !== $signed(expect_s)) begin
        if (bad < 5) $display("FAIL shared frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
        bad = bad + 1;
      end
    end
    e_req = 0;
    check("frames wrong while the copy engine runs", bad, 0);
    if (e_served < 100) begin
      $display("FAIL the copy engine was starved: %0d accesses", e_served);
      fails = fails + 1;
    end else $display("  ok  copy engine served %0d accesses alongside the filler", e_served);
    rd(24'h003C46, v); rd(24'h003C47, v2);
    if ({v2, v} == a0) begin
      $display("FAIL the filler made no accesses");
      fails = fails + 1;
    end else $display("  ok  filler accesses advanced");
    wr(24'h003C3F, 8'h00);

    // ---- 8. no refill window at all: it must starve, and say so ----
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    setup_ch(4'd8, BASE_A, 24'd900, 8'hFF, 8'hFF);
    wr(24'h003C3F, 8'h01);
    repeat (20) run_frame(gl, gr);            // let it start and fill
    yield = 0;
    for (k = 0; k < 700; k = k + 1) run_frame(gl, gr);
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    if (u1 == u0) begin
      $display("FAIL a starved channel reported no underruns");
      fails = fails + 1;
    end else $display("  ok  starving the filler reported %0d underruns", u1 - u0);
    check("starved output is silent", gl, 0);
    yield = 1;

    // ---- 8b. it recovers when the window opens again ----
    //  Without the catch-up in F_CHK the fill position sits behind the drain
    //  for ever, the queued count (unsigned) reads as enormous, and the
    //  channel is silent from then on. So: underruns must STOP, and sound
    //  must come back.
    yield = 1;
    repeat (40) run_frame(gl, gr);
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    bad = 0;
    for (k = 0; k < 60; k = k + 1) begin
      run_frame(gl, gr);
      if (gl !== 16'sd0) bad = bad + 1;     // count the frames that made sound
    end
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("underruns after the window reopened", u1 - u0, 0);
    if (bad < 30) begin
      $display("FAIL the channel stayed silent after the window reopened (%0d of 60 frames)", bad);
      fails = fails + 1;
    end else $display("  ok  sound came back after a starve (%0d of 60 frames)", bad);
    wr(24'h003C3F, 8'h00);

    // ---- 8c. a retrigger starts the sound again from its first sample ----
    //  This is what the per-channel prime is for. Without it a voice that has
    //  already played carries on from where it stopped, which is silence.
    setup_ch(4'd12, BASE_A, 24'd80, 8'hFF, 8'hFF);
    start_sync;
    rd(24'h003C49, v);  check("channel 12 playing", v[4], 1);
    repeat (90) run_frame(gl, gr);          // play it out past its end
    check("quiet at the end of the span", gl, 0);
    // A finished voice has to be let go, or it stays active for ever: still
    // visited every frame, still advancing a source position past the end of
    // its span, still showing as playing. Eight presses would leave eight.
    rd(24'h003C49, v);  check("channel 12 released when it finished", v[4], 0);
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    repeat (30) run_frame(gl, gr);
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("a released channel counts no underruns", u1 - u0, 0);
    wr(24'h003C3F, 8'h00);
    start_sync;                             // and again from the top
    check("a retrigger plays from the first sample", gl, 16'sd1);
    wr(24'h003C3F, 8'h00);

    //  And the whole of a reused channel has to be right, not just its
    //  first sample. The previous sound has to be long enough that the
    //  mixer's position is well past anything the filler reaches before the
    //  new start is issued -- that gap is where the catch-up used to skip
    //  the fill position to the old position and play stale ring contents.
    //  Replaying from the OTHER ramp makes any stale sample read as the
    //  wrong sign at once.
    setup_ch(4'd11, BASE_A, 24'd2000, 8'hFF, 8'hFF);
    start_sync;
    repeat (600) run_frame(gl, gr);         // leave its position around 600
    wr(24'h003C3F, 8'h00);

    setup_ch(4'd11, BASE_B, 24'd600, 8'hFF, 8'hFF);
    start_sync;
    bad = 0;
    if (gr !== -16'sd1) begin
      bad = bad + 1;
      $display("FAIL reused channel first sample: got %0d want -1", gr);
    end
    for (k = 1; k < 500; k = k + 1) begin
      run_frame(gl, gr);
      expect_s = k[15:0] + 16'd1;
      if (gr !== -$signed(expect_s)) begin
        if (bad < 5) $display("FAIL reused channel frame %0d: got %0d want %0d",
                              k, gr, -$signed(expect_s));
        bad = bad + 1;
      end
    end
    check("frames wrong on a reused channel", bad, 0);
    wr(24'h003C3F, 8'h00);

    // ---- 8c2. a voice that starved must still release ----
    //  The catch-up skips a starved channel's fill position forward, and it
    //  can land past the end of the span. Nothing is then fetched there, so
    //  "done" never got set and the voice never released -- which is what
    //  the cart showed with sixteen of them playing.
    setup_ch(4'd13, BASE_A, 24'd400, 8'hFF, 8'hFF);
    start_sync;
    yield = 0;                              // starve it mid-span
    repeat (500) run_frame(gl, gr);
    yield = 1;
    repeat (80) run_frame(gl, gr);           // let the filler catch up and finish
    rd(24'h003C49, v);
    check("a starved voice still releases when its span ends", v[5], 0);

    // ---- 8c3. a reused channel must not be released before it has played ----
    //  At a start the mixer's position is still the previous sound's. A span
    //  that is fully fetched while that stale position still stands looks
    //  exactly like a voice that has run its course, and gets released
    //  without one sample reaching the DAC. Waiting for the mixer to enter
    //  the span is what tells the two apart.
    //
    //  Reaching that state takes some care, and the numbers here are
    //  measured rather than chosen. The stale position makes the queued
    //  count underflow, so the channel reads as over-full and the filler
    //  goes unhungry after about five samples -- which means a longer span
    //  never gets marked finished in this window at all, and cannot show
    //  the bug. Only a span short enough to complete during the pending
    //  start, before hunger is ever recomputed against the stale position,
    //  reaches it: at length 4 the voice is wrongly released, at 6 it is
    //  not. Two earlier versions of this test used 100 and 32 and passed
    //  against the very mutant they were written for.
    //
    //  Nothing is rendered between the start and the check, because
    //  rendering is what replaces the stale position and closes the window.
    setup_ch(4'd6, BASE_A, 24'd4000, 8'hFF, 8'hFF);
    start_sync;
    repeat (60) run_frame(gl, gr);          // leave the mixer past the new span
    wr(24'h003C41, 8'd6); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    setup_ch(4'd6, BASE_B, 24'd4, 8'hFF, 8'hFF);
    wr(24'h003C3F, 8'h01);                  // start it, but render nothing
    repeat (3000) @(posedge clk);           // the filler queues the whole span
    rd(24'h003C48, v);
    check("a reused channel is not released before the mixer reaches it",
          v[6], 1);
    wr(24'h003C41, 8'd6); wr(24'h003C3F, 8'h00);
    repeat (4) run_frame(gl, gr);

    // ---- 8d. the deep queue earns its size, and the burst earns its length ----
    //  Channel 0 draining two samples a frame with the window shut for 400
    //  frames needs 800 samples of queue: a 512-sample queue cannot do it.
    //  Then one short window has to refill all of that before the next gap,
    //  which a filler fetching one sample per visit cannot do.
    setup_ch(4'd0, BASE_A, 24'd3000, 8'hFF, 8'hFF);
    wr(24'h003C3A, 8'h02);                  // step 2.0: two samples per frame
    yield = 1;
    start_sync;
    repeat (60) run_frame(gl, gr);          // fill the queue right up
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};

    yield = 0;                              // gap one: 800 samples drained
    repeat (400) run_frame(gl, gr);
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("underruns across a gap only the deep queue covers", u1 - u0, 0);

    yield = 1;                              // one short window to catch up
    //  The filler counts samples fetched and visits made separately, so the
    //  one divided by the other IS the burst length. Measuring it beats
    //  timing the refill: a window generous enough to be stable in
    //  simulation is also generous enough for a filler fetching one sample
    //  per visit to keep up, which is why the timing version of this check
    //  passed against that very mutant.
    rd(24'h003C46, v);  rd(24'h003C47, v2);  u0  = {v2[7:0], v[7:0]};
    rd(24'h003C50, v);  rd(24'h003C51, v2);  q0v = {v2[7:0], v[7:0]};
    repeat (12) run_frame(gl, gr);
    rd(24'h003C46, v);  rd(24'h003C47, v2);  u1  = {v2[7:0], v[7:0]};
    rd(24'h003C50, v);  rd(24'h003C51, v2);  q1v = {v2[7:0], v[7:0]};
    check("the deep refill fetches a burst per visit, not a sample",
          ((u1 - u0) >= 8 * (q1v - q0v)) && (q1v != q0v), 1);
    yield = 0;
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    repeat (400) run_frame(gl, gr);         // gap two, on what that window fetched
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("underruns after a short refill window", u1 - u0, 0);
    yield = 1;
    wr(24'h003C3F, 8'h00);

    // ---- 9. the SD DMA cutting in is survivable ----
    wr(24'h003C3F, 8'h00);
    setup_ch(4'd9, BASE_A, 24'd300, 8'hFF, 8'hFF);
    start_sync;
    bad = 0;
    fork
      begin : dma_run
        for (k = 1; k < 300; k = k + 1) begin
          run_frame(gl, gr);
          expect_s = k[15:0] + 16'd1;
          if (gl !== $signed(expect_s)) begin
            if (bad < 5) $display("FAIL dma frame %0d: got %0d want %0d", k, gl, $signed(expect_s));
            bad = bad + 1;
          end
        end
      end
      begin : dma_gate
        while (1) begin
          sd_dma = 0; repeat (4000) @(posedge clk);
          sd_dma = 1; repeat (1200) @(posedge clk);
        end
      end
    join_any
    disable dma_gate;
    disable dma_run;
    sd_dma = 0;
    check("frames wrong while the SD DMA cuts in", bad, 0);

    // ---- 9a. a client that withdraws must not wedge the port ----
    //  The arbiter grants on a request and holds the grant until the access
    //  acknowledges. A client that drops its request before the access
    //  starts -- which the filler does every time a refill window closes on
    //  it -- would leave the grant waiting for an acknowledgement that can
    //  never arrive, and every later request from either client queues
    //  behind it for ever. That is a dead audio path, and it is what the
    //  cart was doing.
    wr(24'h003C40, 8'h01);
    setup_ch(4'd15, BASE_A, 24'd4000, 8'hFF, 8'hFF);
    start_sync;
    rd(24'h003C46, v); rd(24'h003C47, v2); a0 = {v2[7:0], v[7:0]};
    for (k = 0; k < 40; k = k + 1) begin
      @(negedge clk); e_req = 1;          // ask, then withdraw a cycle later
      @(negedge clk); e_req = 0;
      repeat (24) @(posedge clk);
    end
    repeat (20) run_frame(gl, gr);
    rd(24'h003C46, v); rd(24'h003C47, v2);
    if ({v2[7:0], v[7:0]} == a0) begin
      $display("FAIL the port wedged after a client withdrew its request");
      fails = fails + 1;
    end else $display("  ok  the port survived 40 withdrawn requests");
    bad = 0;
    for (k = 0; k < 40; k = k + 1) begin
      run_frame(gl, gr);
      if (gl === 16'sd0) bad = bad + 1;
    end
    check("silent frames after the withdrawals", bad, 0);
    wr(24'h003C3F, 8'h00);

    // ---- 9b. the 65816 can ask for silence, and that is the reliable way ----
    wr(24'h003C40, 8'h01);
    setup_ch(4'd14, BASE_A, 24'd4000, 8'hFF, 8'hFF);
    start_sync;
    rd(24'h003C49, v);  check("channel 14 playing before the soft reset", v[6], 1);
    wr(24'h003C43, 8'h01);                   // the API call
    repeat (24) @(posedge clk);
    rd(24'h003C49, v);  check("nothing playing after the soft reset", v, 8'h00);
    rd(24'h003C40, v);  check("mixer off the DAC after the soft reset", v, 8'h00);
    rd(24'h003C44, v);  rd(24'h003C45, v2);
    check("underruns zeroed by the soft reset", {v2, v}, 0);
    rd(24'h003C43, v);  check("the soft reset clears itself", v, 8'h00);
    repeat (4) run_frame(gl, gr);
    check("silent after the soft reset", gl, 0);

    // ---- 10. a console reset silences everything ----
    //  Nothing else stops a voice: the mixer runs with nobody driving it, so
    //  a sound from the last run would play on through a reset, eating
    //  refill bandwidth and counting underruns before the next ROM has asked
    //  for anything. That is what the cart saw.
    wr(24'h003C40, 8'h01);
    setup_ch(4'd13, BASE_A, 24'd4000, 8'hFF, 8'hFF);
    start_sync;
    rd(24'h003C49, v);   check("channel 13 playing before the reset", v[5], 1);
    rd(24'h003C40, v);   check("mixer on before the reset", v, 8'h01);

    @(negedge clk); snes_dead = 1;
    repeat (8) @(posedge clk);
    @(negedge clk); snes_dead = 0;
    repeat (8) @(posedge clk);

    rd(24'h003C48, v);   check("nothing playing after the reset", v, 8'h00);
    rd(24'h003C49, v2);  check("nothing playing after the reset, high", v2, 8'h00);
    rd(24'h003C40, v);   check("mixer off the DAC after the reset", v, 8'h00);
    repeat (4) run_frame(gl, gr);
    check("silent after the reset", gl, 0);
    rd(24'h003C44, u0); rd(24'h003C45, v2); u0 = {v2[7:0], u0[7:0]};
    repeat (20) run_frame(gl, gr);
    rd(24'h003C44, u1); rd(24'h003C45, v2); u1 = {v2[7:0], u1[7:0]};
    check("no underruns counted after the reset", u1 - u0, 0);

    // ---- 11. the voice cap ----
    //  The filler is shared, so a start the refill window cannot carry does
    //  not spoil that one voice -- it spoils every voice at once. The cap is
    //  what turns that into a start that simply does not happen, and the
    //  drop count is what lets a game tune the number on real frames.
    wr(24'h003C57, 8'd3);
    rd(24'h003C57, v);   check("the cap reads back", v, 8'd3);
    wr(24'h003C40, 8'h01);

    setup_ch(4'd0, BASE_A, 24'd4000, 8'hFF, 8'hFF); wr(24'h003C3F, 8'h01);
    setup_ch(4'd1, BASE_A, 24'd4000, 8'hFF, 8'hFF); wr(24'h003C3F, 8'h01);
    setup_ch(4'd2, BASE_A, 24'd4000, 8'hFF, 8'hFF); wr(24'h003C3F, 8'h01);
    rd(24'h003C48, v);   check("three voices allowed under a cap of three", v, 8'h07);
    rd(24'h003C5E, v);   check("nothing refused yet", v, 8'd0);

    setup_ch(4'd3, BASE_A, 24'd4000, 8'hFF, 8'hFF); wr(24'h003C3F, 8'h01);
    rd(24'h003C48, v);   check("the fourth voice does not start", v, 8'h07);
    rd(24'h003C5E, v);   check("the refused start is counted", v, 8'd1);

    //  Retriggering a voice that is already sounding is not a new voice. A
    //  cap that refused it would silently kill looping and restarted sounds.
    wr(24'h003C41, 8'd1); wr(24'h003C3F, 8'h01);
    rd(24'h003C48, v);   check("a retrigger at the cap is allowed", v, 8'h07);
    rd(24'h003C5E, v);   check("a retrigger is not a refusal", v, 8'd1);

    //  Freeing a voice makes room for the next one.
    wr(24'h003C41, 8'd0); wr(24'h003C3F, 8'h00);
    rd(24'h003C48, v);   check("stopping frees the slot", v, 8'h06);
    setup_ch(4'd3, BASE_A, 24'd4000, 8'hFF, 8'hFF); wr(24'h003C3F, 8'h01);
    rd(24'h003C48, v);   check("the freed slot takes the next start", v, 8'h0E);
    rd(24'h003C5E, v);   check("nothing refused once there is room", v, 8'd1);

    //  Out of range means all of them, so a game that never writes the
    //  register behaves exactly as it did before the cap existed.
    wr(24'h003C57, 8'd0);   rd(24'h003C57, v);
    check("a cap of zero means all sixteen", v, 8'd16);
    wr(24'h003C57, 8'd99);  rd(24'h003C57, v);
    check("a cap over sixteen means sixteen", v, 8'd16);

    wr(24'h003C57, 8'd3);
    wr(24'h003C43, 8'h01);
    repeat (32) @(posedge clk);
    rd(24'h003C5E, v);   check("the soft reset clears the drop count", v, 8'd0);
    rd(24'h003C57, v);   check("the soft reset restores the full cap", v, 8'd16);

    if (fails == 0) $display("AUDIO TB PASS");
    else            $display("AUDIO TB FAIL: %0d", fails);
    $finish;
  end

endmodule
