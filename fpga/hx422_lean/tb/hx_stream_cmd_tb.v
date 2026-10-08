`timescale 1 ns / 1 ns
// ============================================================
//  hx_stream_cmd_tb.v -- the stream SPI commands, against the real buffer.
//
//  Drives the cmd_ready/param_ready/byte_cnt interface that spi.v presents,
//  with hx_stream_cmd and hx_stream_buf wired together as they are in
//  main.v. So this checks the two halves agree, which a bench for either
//  one alone cannot.
//
//  The properties that matter:
//    - a burst is ONE address followed by data, and lands consecutively.
//      This is the form the DMA drain produces, and if the address did not
//      auto-increment every byte of a burst would overwrite one sample.
//    - a burst resuming after a gap continues where it left off, because
//      the drain is split across SysTick ticks and must not need a new
//      address each time
//    - STREAM_DATA and STREAM_BURST agree, so the cheap path and the fast
//      path cannot disagree about where a byte goes
//    - a lane's read position comes back on the right opcode, and only
//      claims MISO for the read opcodes
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stream_cmd_tb;

  reg clk = 1'b0;
  always #5 clk = ~clk;

  reg         rst = 1'b1;
  reg         cmd_ready = 1'b0, param_ready = 1'b0;
  reg  [7:0]  cmd_data = 8'd0, param_data = 8'd0;
  reg  [31:0] byte_cnt = 32'd0;
  reg  [23:0] rdpos0 = 24'd0, rdpos1 = 24'd0;
  reg  [23:0] wrpos0 = 24'd0, wrpos1 = 24'd0;
  wire        rst_wr, rst_lane;
  //  Latched, not sampled. rst_wr is a one-cycle strobe assigned
  //  non-blocking, so it has not landed when spi_param returns and is gone
  //  again by the next edge -- checking it directly fails whichever side of
  //  the edge you look. Counting it the way the audio bench counts
  //  FILL_REQ is race-free and is the third time this bench has needed it.
  integer rstwr_hits = 0;
  reg     rstwr_lane = 1'bx;
  always @(posedge clk) if (rst_wr) begin
    rstwr_hits = rstwr_hits + 1;
    rstwr_lane = rst_lane;
  end

  wire        set_addr, wr, dout_en;
  wire [11:0] addr;
  wire [7:0]  wdata, dout;

  reg         f_lane = 1'b0;
  reg  [9:0]  f_off = 10'd0;
  wire [15:0] f_data;
  wire [23:0] wr_pos0, wr_pos1;

  integer errors = 0;

  hx_stream_cmd cmd (
    .clk(clk), .rst(rst),
    .cmd_ready(cmd_ready), .param_ready(param_ready),
    .cmd_data(cmd_data), .param_data(param_data), .spi_byte_cnt(byte_cnt),
    .set_addr(set_addr), .addr(addr), .wr(wr), .wdata(wdata),
    .rst_wr(rst_wr), .rst_lane(rst_lane),
    .rdpos0(rdpos0), .rdpos1(rdpos1),
    .wrpos0(wrpos0), .wrpos1(wrpos1),
    .dout(dout), .dout_en(dout_en)
  );

  hx_stream_buf buf0 (
    .clk(clk), .rst(rst),
    .mcu_set_addr(set_addr), .mcu_addr(addr), .mcu_wr(wr), .mcu_data(wdata),
    .f_lane(f_lane), .f_off(f_off), .f_data(f_data),
    .wr_pos0(wr_pos0), .wr_pos1(wr_pos1)
  );

  task check(input [255:0] name, input integer got, input integer want);
    begin
      if (got !== want) begin
        $display("FAIL %0s: got %0d want %0d", name, got, want);
        errors = errors + 1;
      end else
        $display("  ok  %0s = %0d", name, got);
    end
  endtask

  //  One SPI transaction: CS low, a command byte, then parameters. byte_cnt
  //  resets with CS and reads (index + 1) when a parameter is handled,
  //  which is spi.v's convention.
  task spi_start(input [7:0] c);
    begin
      byte_cnt  <= 32'd0;
      cmd_data  <= c;
      @(posedge clk);
      cmd_ready <= 1'b1;
      @(posedge clk);
      cmd_ready <= 1'b0;
      byte_cnt  <= 32'd1;
      @(posedge clk);
    end
  endtask

  task spi_param(input [7:0] d);
    begin
      param_data  <= d;
      byte_cnt    <= byte_cnt + 32'd1;
      @(posedge clk);
      param_ready <= 1'b1;
      @(posedge clk);
      param_ready <= 1'b0;
      //  Two settle edges, not one. The strobe goes through hx_stream_cmd
      //  before it reaches the buffer -- param_ready is registered into
      //  wr, then the buffer registers the write -- so wr_pos lands a
      //  cycle later here than in the buffer's own bench, where wr is
      //  driven directly. One edge read the pointer from before the last
      //  write and made an 8-sample burst look like 7.
      @(posedge clk);
      @(posedge clk);
    end
  endtask

  task rsample(input ln, input [9:0] off);
    begin
      @(posedge clk); f_lane <= ln; f_off <= off;
      @(posedge clk);
      @(posedge clk);
    end
  endtask

  //  STREAM_ADDR, as the firmware will send it.
  task set_stream_addr(input [11:0] a);
    begin
      spi_start(8'hd4);
      spi_param(a[7:0]);
      spi_param({4'd0, a[11:8]});
    end
  endtask

  integer k;

  initial begin
    repeat (4) @(posedge clk);
    rst <= 1'b0;
    @(posedge clk);

    // ---- 1. STREAM_DATA, the cheap per-byte form ---------------------
    set_stream_addr(12'd0);
    spi_start(8'hd5); spi_param(8'h34);           // low byte
    spi_start(8'hd5); spi_param(8'h12);           // high byte
    rsample(1'b0, 10'd0);
    check("STREAM_DATA writes a sample", f_data, 16'h1234);
    check("and moved the write pointer by one sample", wr_pos0, 1);

    // ---- 2. STREAM_BURST: one address, then only data -----------------
    //  Each sample is its own value so a stuck address shows as the wrong
    //  number rather than as a plausible one.
    set_stream_addr(12'd0);
    spi_start(8'hd6);
    for (k = 0; k < 8; k = k + 1) begin
      spi_param((k[7:0] + 8'd1));                 // low byte  = k+1
      spi_param(8'h80 + k[7:0]);                  // high byte = 0x80+k
    end
    check("an 8-sample burst moved the pointer by 8", wr_pos0 - 1, 8);

    rsample(1'b0, 10'd0);
    check("burst sample 0", f_data, 16'h8001);
    rsample(1'b0, 10'd7);
    check("burst sample 7", f_data, 16'h8708);

    // ---- 3. a burst resumes where the last one stopped ---------------
    //  The drain is split across SysTick ticks, so this must not need a
    //  fresh address: the hardware pointer is the whole mechanism.
    spi_start(8'hd6);
    spi_param(8'hEE); spi_param(8'hFF);           // should land at sample 8
    rsample(1'b0, 10'd8);
    check("a second burst continued at sample 8", f_data, 16'hFFEE);
    check("and the pointer is now at 9", wr_pos0 - 1, 9);

    // ---- 4. the two write forms agree --------------------------------
    //  Same target by two routes. If the cheap path and the DMA path
    //  disagreed about where a byte goes, a stream would be fine in
    //  bring-up and broken in the game, or the reverse.
    set_stream_addr(12'd2048);                    // lane 1, sample 0
    spi_start(8'hd5); spi_param(8'hAA);
    spi_start(8'hd5); spi_param(8'h55);
    rsample(1'b1, 10'd0);
    check("STREAM_DATA into lane 1", f_data, 16'h55AA);

    set_stream_addr(12'd2050);                    // lane 1, sample 1
    spi_start(8'hd6);
    spi_param(8'hAA); spi_param(8'h55);
    rsample(1'b1, 10'd1);
    check("STREAM_BURST writes the same value", f_data, 16'h55AA);
    check("lane 1 counted both samples", wr_pos1, 2);
    check("lane 0 untouched by lane 1 writes", wr_pos0 - 1, 9);

    // ---- 5. the read position comes back on the right opcode ---------
    //  A distinct byte in a distinct position per lane, so a wrong lane
    //  and a wrong byte are different failures rather than both reading 0.
    rdpos0 = 24'h0000AA;
    rdpos1 = 24'hBB0000;

    spi_start(8'hd8);
    check("rdpos lane 0, byte 0", dout, 8'hAA);
    check("the read opcode claims MISO", dout_en, 1);
    spi_param(8'h00);
    check("rdpos lane 0, byte 1", dout, 8'h00);
    spi_param(8'h00);
    check("rdpos lane 0, byte 2", dout, 8'h00);

    spi_start(8'hd9);
    spi_param(8'h00);
    spi_param(8'h00);
    check("rdpos lane 1, byte 2", dout, 8'hBB);
    check("the lane 1 opcode claims MISO", dout_en, 1);

    // ---- 5b. and so does the WRITE position, on its own opcodes ------
    //  All three bytes distinct and non-zero, unlike the rdpos case above
    //  where lane 0 is AA,00,00 and a byte-order fault would read as a
    //  pass. This is the number the cart is about to be trusted to report,
    //  so it gets the test it deserves rather than the one beside it.
    wrpos0 = 24'h3C2A19;
    wrpos1 = 24'h7E5D4B;

    spi_start(8'hda);
    check("wrpos lane 0, low",  dout, 8'h19);
    check("the wrpos opcode claims MISO", dout_en, 1);
    spi_param(8'h00);
    check("wrpos lane 0, mid",  dout, 8'h2A);
    spi_param(8'h00);
    check("wrpos lane 0, high", dout, 8'h3C);

    spi_start(8'hdb);
    check("wrpos lane 1, low",  dout, 8'h4B);
    spi_param(8'h00);
    check("wrpos lane 1, mid",  dout, 8'h5D);
    spi_param(8'h00);
    check("wrpos lane 1, high", dout, 8'h7E);

    //  and the read opcodes must still answer their own lanes, not be
    //  shadowed by the two new ones sharing the mux
    spi_start(8'hd8);
    check("rdpos still answers after wrpos exists", dout, 8'hAA);

    // ---- 5c. the write-pointer reset, and which lane it names --------
    //  The command that makes a reopened lane share an origin with the
    //  ARM's lane_wr and the filler's f_off. A reset that fires for the
    //  wrong lane is worse than one that does not fire at all: it would
    //  silence the OTHER stream, so the lane bit is checked both ways.
    rstwr_hits = 0;
    spi_start(8'hdc);
    @(posedge clk);
    check("rstwr does not fire on the opcode alone", rstwr_hits, 0);
    spi_param(8'h00);
    @(posedge clk); @(posedge clk);
    check("rstwr fires once on its parameter", rstwr_hits, 1);
    check("and names lane 0",                  rstwr_lane, 0);

    spi_start(8'hdc);
    spi_param(8'h01);
    @(posedge clk); @(posedge clk);
    check("rstwr fires once more for lane 1",  rstwr_hits, 2);
    check("and names lane 1",                  rstwr_lane, 1);

    //  A pulse, not a level: a level would keep the pointer pinned at zero
    //  while the ARM was filling the lane. One hit per parameter, checked
    //  above, is exactly that -- several hits would mean a stuck strobe.
    repeat (4) @(posedge clk);
    check("rstwr stays a pulse",               rstwr_hits, 2);

    // ---- 6. a write opcode must NOT claim MISO -----------------------
    //  Otherwise every other command on the bus answers from the wrong
    //  module, which would break the firmware in ways nothing here tests.
    spi_start(8'hd6);
    check("a write opcode leaves MISO to mcu_cmd", dout_en, 0);
    spi_start(8'hd0);
    check("and so does a stock opcode", dout_en, 0);

    if (errors == 0) $display("STREAM CMD TB PASS");
    else             $display("STREAM CMD TB FAIL: %0d", errors);
    $finish;
  end

endmodule
