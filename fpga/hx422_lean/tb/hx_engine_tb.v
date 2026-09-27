`timescale 1 ns / 1 ns
// hx_engine_tb.v — directed, self-checking test of hx_engine.v (T5).
// A small PSRAM model answers the engine's word requests.
module hx_engine_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg  [15:0] alow = 16'h0000;
  reg         rd_start = 0, wr_end = 0;
  reg   [7:0] din = 8'h00;
  wire        scratch_hit, stage_hit, ereg_hit, busy;
  wire  [7:0] dout;
  wire        p_req, p_we;
  wire [23:0] p_addr;
  wire [15:0] p_wdata;
  reg  [15:0] p_rdata;
  reg         p_ack = 0;
  integer     fails = 0;

  always #5.208 clk = ~clk;

  hx_engine dut (.clk(clk), .addr_q(addr), .addr_low(alow), .rd_start(rd_start),
                 .wr_end(wr_end), .din(din), .scratch_hit(scratch_hit),
                 .stage_hit(stage_hit), .ereg_hit(ereg_hit), .dout(dout),
                 .psram_req(p_req), .psram_we(p_we), .psram_addr(p_addr),
                 .psram_wdata(p_wdata), .psram_rdata(p_rdata),
                 .psram_ack(p_ack), .busy(busy));

  // ---- PSRAM model: 64 KB of words, answers after a few cycles ----
  reg [15:0] mem [0:32767];
  integer    delay = 0;
  always @(posedge clk) begin
    p_ack <= 1'b0;
    if (p_req & ~p_ack) begin
      if (delay == 6) begin
        if (p_we) mem[p_addr[16:1]] <= p_wdata;
        p_rdata <= mem[p_addr[16:1]];
        p_ack   <= 1'b1;
        delay   <= 0;
      end else delay <= delay + 1;
    end else delay <= 0;
  end

  task check(input [255:0] what, input [63:0] got, input [63:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; alow = a[15:0]; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask

  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a; alow = a[15:0];
      @(negedge clk); rd_start = 1;
      @(negedge clk); rd_start = 0;
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  // start a job and wait for it
  task job(input [23:0] src, input [23:0] dst, input [15:0] len,
           input [1:0] ssp, input [1:0] dsp, input [7:0] fill, input [7:0] cmd);
    integer guard;
    begin
      wr(24'h003C10, src[7:0]);   wr(24'h003C11, src[15:8]);  wr(24'h003C12, src[23:16]);
      wr(24'h003C13, dst[7:0]);   wr(24'h003C14, dst[15:8]);  wr(24'h003C15, dst[23:16]);
      wr(24'h003C16, len[7:0]);   wr(24'h003C17, len[15:8]);
      wr(24'h003C18, {4'd0, dsp, ssp});
      wr(24'h003C19, fill);
      wr(24'h003C1A, cmd);
      guard = 0;
      while (busy && guard < 400000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 400000) begin $display("FAIL job never finished"); fails = fails + 1; end
    end
  endtask

  reg [7:0]  b;
  integer    i;
  integer    guard;

  function [7:0] pat(input integer k);
    pat = (k * 7 + 3) & 8'hFF;
  endfunction

  initial begin
    for (i = 0; i < 32768; i = i + 1) mem[i] = 16'h0000;
    // source pattern at PSRAM 0x1000: byte i = i*7+3
    for (i = 0; i < 128; i = i + 1)
      mem[(24'h001000 >> 1) + i] = {pat(2*i+1), pat(2*i)};
    repeat (4) @(negedge clk);

    // ---- decode ----
    @(negedge clk); addr = 24'h003400; #1 check("scratch hit $3400", scratch_hit, 1);
    @(negedge clk); addr = 24'h003BFF; #1 check("scratch hit $3BFF", scratch_hit, 1);
    @(negedge clk); addr = 24'h0033FF; #1 check("no scratch at $33FF", scratch_hit, 0);
    @(negedge clk); addr = 24'h003C00; #1 check("no scratch at $3C00", scratch_hit, 0);
    @(negedge clk); addr = 24'h306000; #1 check("stage hit $30:6000", stage_hit, 1);
    @(negedge clk); addr = 24'h307FFF; #1 check("stage hit $30:7FFF", stage_hit, 1);
    @(negedge clk); addr = 24'h305FFF; #1 check("no stage at $30:5FFF", stage_hit, 0);
    // 16 KB of staging: bank $31 is its upper half, bank $32 is not staging
    @(negedge clk); addr = 24'h316000; #1 check("stage hit $31:6000", stage_hit, 1);
    @(negedge clk); addr = 24'h317FFF; #1 check("stage hit $31:7FFF", stage_hit, 1);
    @(negedge clk); addr = 24'h326000; #1 check("no stage in bank $32", stage_hit, 0);
    @(negedge clk); addr = 24'h003C10; #1 check("engine regs $3C10", ereg_hit, 1);

    // ---- the 65816 can use scratch and staging directly ----
    wr(24'h003400, 8'h11); wr(24'h003BFF, 8'h22);
    wr(24'h306000, 8'h33); wr(24'h307FFF, 8'h44);
    rd(24'h003400, b); check("scratch low byte",  b, 8'h11);
    rd(24'h003BFF, b); check("scratch high byte", b, 8'h22);
    rd(24'h306000, b); check("stage low byte",    b, 8'h33);
    rd(24'h307FFF, b); check("stage high byte",   b, 8'h44);

    //  The upper bank is the same flat space, 8 KB further along: a byte
    //  written at $31:6000 must not collide with $30:6000.
    wr(24'h316000, 8'h55);
    wr(24'h317FFF, 8'h66);
    rd(24'h316000, b); check("stage bank 1 low byte",  b, 8'h55);
    rd(24'h317FFF, b); check("stage bank 1 high byte", b, 8'h66);
    rd(24'h306000, b); check("bank 0 untouched by bank 1", b, 8'h33);
    rd(24'h307FFF, b); check("bank 0 high untouched",      b, 8'h44);
    rd(24'h803400, b); check("scratch A22 mirror", b, 8'h11);

    // ---- registers read back, and the busy flag starts clear ----
    wr(24'h003C10, 8'hAA); rd(24'h003C10, b); check("src low readback", b, 8'hAA);
    rd(24'h003C1B, b); check("not busy", b, 8'h00);

    // ---- PSRAM -> scratch ----
    job(24'h001000, 24'h000000, 16'd256, 2'd0, 2'd1, 8'h00, 8'h01);
    for (i = 0; i < 256; i = i + 17) begin
      rd(24'h003400 + i, b);
      check("psram -> scratch", b, pat(i));
    end

    // ---- scratch -> staging ----
    job(24'h000000, 24'h000100, 16'd256, 2'd1, 2'd2, 8'h00, 8'h01);
    for (i = 0; i < 256; i = i + 29) begin
      rd(24'h306100 + i, b);
      check("scratch -> stage", b, pat(i));
    end

    //  A copy that crosses the 8 KB bank boundary inside staging. The engine
    //  sees one flat 16 KB space, so this is the case that proves the two
    //  banks really are halves of one window and not two separate 8 KB
    //  blocks that happen to decode.
    //  32 bytes either side of offset 8192: the word at that offset has its
    //  low byte in bank $30 and its high byte in bank $31.
    for (i = 0; i < 32; i = i + 1)
      mem[(24'h004000 >> 1) + i] = {8'hC0 + i[7:0], 8'hA0 + i[7:0]};
    job(24'h004000, 24'd8160, 16'd64, 2'd0, 2'd2, 8'h00, 8'h01);
    for (i = 0; i < 16; i = i + 1) begin
      rd(24'h307FE0 + 2*i, b);
      check("across the bank split, low half even", b, 8'hA0 + i[7:0]);
      rd(24'h307FE1 + 2*i, b);
      check("across the bank split, low half odd",  b, 8'hC0 + i[7:0]);
    end
    for (i = 0; i < 16; i = i + 1) begin
      rd(24'h316000 + 2*i, b);
      check("across the bank split, high half even", b, 8'hA0 + 16 + i[7:0]);
      rd(24'h316001 + 2*i, b);
      check("across the bank split, high half odd",  b, 8'hC0 + 16 + i[7:0]);
    end

    // ---- staging -> PSRAM ----
    job(24'h000100, 24'h002000, 16'd256, 2'd2, 2'd0, 8'h00, 8'h01);
    for (i = 0; i < 128; i = i + 13)
      check("stage -> psram", mem[(24'h002000 >> 1) + i],
            {pat(2*i+1), pat(2*i)});

    // ---- fill, into PSRAM and into scratch ----
    job(24'h000000, 24'h003000, 16'd64, 2'd0, 2'd0, 8'h5A, 8'h02);
    for (i = 0; i < 32; i = i + 7)
      check("fill psram", mem[(24'h003000 >> 1) + i], 16'h5A5A);
    wr(24'h003820, 8'h00);   // known value just past the fill
    job(24'h000000, 24'h000400, 16'd32, 2'd0, 2'd1, 8'hC3, 8'h02);
    rd(24'h003800, b); check("fill scratch first", b, 8'hC3);
    rd(24'h00381F, b); check("fill scratch last",  b, 8'hC3);
    rd(24'h003820, b); check("fill stopped at len", b, 8'h00);

    // ---- a job must not run past its length, and 0 does nothing ----
    check("mem after fill, next word untouched", mem[(24'h003000 >> 1) + 32], 16'h0000);
    wr(24'h003C16, 8'h00); wr(24'h003C17, 8'h00); wr(24'h003C1A, 8'h01);
    @(negedge clk); check("length 0 starts nothing", busy, 0);

    // ---- the job queue: two jobs posted, one write to start them ----
    //  Entry 0 copies PSRAM -> scratch, entry 1 fills staging. Both are what
    //  the 65816 would have written to the engine itself, so a pass here is
    //  the walker driving the same path rather than a second one.
    for (i = 0; i < 64; i = i + 1) mem[(24'h006000 >> 1) + i] = {8'h70 + i[7:0], 8'h50 + i[7:0]};

    wr(24'h003410, 8'h01);                       // entry 0: command = copy
    wr(24'h003411, 8'h04);                       // spaces: PSRAM -> scratch
    wr(24'h003412, 8'h00); wr(24'h003413, 8'h60); wr(24'h003414, 8'h00);   // src $006000
    wr(24'h003415, 8'h00); wr(24'h003416, 8'h04); wr(24'h003417, 8'h00);   // dst 1024,
                                                   // clear of the queue itself
    wr(24'h003418, 8'h40); wr(24'h003419, 8'h00);                          // len 64
    wr(24'h00341A, 8'h00);

    wr(24'h003420, 8'h02);                       // entry 1: command = fill
    wr(24'h003421, 8'h0A);                       // spaces: -> staging
    wr(24'h003422, 8'h00); wr(24'h003423, 8'h00); wr(24'h003424, 8'h00);
    wr(24'h003425, 8'h00); wr(24'h003426, 8'h04); wr(24'h003427, 8'h00);   // dst 1024
    wr(24'h003428, 8'h20); wr(24'h003429, 8'h00);                          // len 32
    wr(24'h00342A, 8'h5A);                                                 // fill $5A

    wr(24'h003400, 8'h02);                       // two entries posted
    rd(24'h003C1B, b); check("queue idle before it is started", b[2:1], 2'b00);
    wr(24'h003C1A, 8'h04);                       // one write starts the walk

    guard = 0;
    while (guard < 200000) begin
      rd(24'h003C1B, b);
      if (b[2]) guard = 200000; else guard = guard + 1;
    end
    rd(24'h003C1B, b);
    check("the queue reports done", b[2], 1);
    check("and is no longer running", b[1], 0);

    for (i = 0; i < 64; i = i + 8) begin
      rd(24'h003800 + i, b);       // scratch offset 1024 reads at $3800
      check("queue entry 0 copied PSRAM -> scratch",
            b, (i[0]) ? (8'h70 + i[7:1]) : (8'h50 + i[7:1]));
    end
    for (i = 0; i < 32; i = i + 7) begin
      rd(24'h306000 + 1024 + i, b);
      check("queue entry 1 filled staging", b, 8'h5A);
    end

    if (fails == 0) $display("PASS: hx_engine directed test");
    else            $display("FAIL: %0d checks failed", fails);
    $finish;
  end
endmodule
