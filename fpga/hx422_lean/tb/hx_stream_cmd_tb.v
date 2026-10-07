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
  reg  [23:0] rdpos0 = 24'd0, rdpos1 = 24'd0, rdpos2 = 24'd0, rdpos3 = 24'd0;

  wire        set_addr, wr, dout_en;
  wire [12:0] addr;
  wire [7:0]  wdata, dout;

  reg  [1:0]  f_lane = 2'd0;
  reg  [9:0]  f_off = 10'd0;
  wire [15:0] f_data;
  wire [23:0] wr_pos0, wr_pos1, wr_pos2, wr_pos3;

  integer errors = 0;

  hx_stream_cmd cmd (
    .clk(clk), .rst(rst),
    .cmd_ready(cmd_ready), .param_ready(param_ready),
    .cmd_data(cmd_data), .param_data(param_data), .spi_byte_cnt(byte_cnt),
    .set_addr(set_addr), .addr(addr), .wr(wr), .wdata(wdata),
    .rdpos0(rdpos0), .rdpos1(rdpos1), .rdpos2(rdpos2), .rdpos3(rdpos3),
    .dout(dout), .dout_en(dout_en)
  );

  hx_stream_buf buf0 (
    .clk(clk), .rst(rst),
    .mcu_set_addr(set_addr), .mcu_addr(addr), .mcu_wr(wr), .mcu_data(wdata),
    .f_lane(f_lane), .f_off(f_off), .f_data(f_data),
    .wr_pos0(wr_pos0), .wr_pos1(wr_pos1), .wr_pos2(wr_pos2), .wr_pos3(wr_pos3)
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

  task rsample(input [1:0] ln, input [9:0] off);
    begin
      @(posedge clk); f_lane <= ln; f_off <= off;
      @(posedge clk);
      @(posedge clk);
    end
  endtask

  //  STREAM_ADDR, as the firmware will send it.
  task set_stream_addr(input [12:0] a);
    begin
      spi_start(8'hd4);
      spi_param(a[7:0]);
      spi_param({3'd0, a[12:8]});
    end
  endtask

  integer k;

  initial begin
    repeat (4) @(posedge clk);
    rst <= 1'b0;
    @(posedge clk);

    // ---- 1. STREAM_DATA, the cheap per-byte form ---------------------
    set_stream_addr(13'd0);
    spi_start(8'hd5); spi_param(8'h34);           // low byte
    spi_start(8'hd5); spi_param(8'h12);           // high byte
    rsample(2'd0, 10'd0);
    check("STREAM_DATA writes a sample", f_data, 16'h1234);
    check("and moved the write pointer by one sample", wr_pos0, 1);

    // ---- 2. STREAM_BURST: one address, then only data -----------------
    //  Each sample is its own value so a stuck address shows as the wrong
    //  number rather than as a plausible one.
    set_stream_addr(13'd0);
    spi_start(8'hd6);
    for (k = 0; k < 8; k = k + 1) begin
      spi_param((k[7:0] + 8'd1));                 // low byte  = k+1
      spi_param(8'h80 + k[7:0]);                  // high byte = 0x80+k
    end
    check("an 8-sample burst moved the pointer by 8", wr_pos0 - 1, 8);

    rsample(2'd0, 10'd0);
    check("burst sample 0", f_data, 16'h8001);
    rsample(2'd0, 10'd7);
    check("burst sample 7", f_data, 16'h8708);

    // ---- 3. a burst resumes where the last one stopped ---------------
    //  The drain is split across SysTick ticks, so this must not need a
    //  fresh address: the hardware pointer is the whole mechanism.
    spi_start(8'hd6);
    spi_param(8'hEE); spi_param(8'hFF);           // should land at sample 8
    rsample(2'd0, 10'd8);
    check("a second burst continued at sample 8", f_data, 16'hFFEE);
    check("and the pointer is now at 9", wr_pos0 - 1, 9);

    // ---- 4. the two write forms agree --------------------------------
    //  Same target by two routes. If the cheap path and the DMA path
    //  disagreed about where a byte goes, a stream would be fine in
    //  bring-up and broken in the game, or the reverse.
    set_stream_addr(13'd2048);                    // lane 1, sample 0
    spi_start(8'hd5); spi_param(8'hAA);
    spi_start(8'hd5); spi_param(8'h55);
    rsample(2'd1, 10'd0);
    check("STREAM_DATA into lane 1", f_data, 16'h55AA);

    set_stream_addr(13'd2050);                    // lane 1, sample 1
    spi_start(8'hd6);
    spi_param(8'hAA); spi_param(8'h55);
    rsample(2'd1, 10'd1);
    check("STREAM_BURST writes the same value", f_data, 16'h55AA);
    check("lane 1 counted both samples", wr_pos1, 2);
    check("lane 0 untouched by lane 1 writes", wr_pos0 - 1, 9);

    //  Lane 3 reached by command, not just by the buffer's own bench: the
    //  address decode has to carry the top lane too.
    set_stream_addr(13'd6144);                    // lane 3, sample 0
    spi_start(8'hd6);
    spi_param(8'h0D); spi_param(8'hF0);
    rsample(2'd3, 10'd0);
    check("STREAM_BURST reaches lane 3", f_data, 16'hF00D);
    check("lane 3 counted its sample", wr_pos3, 1);

    // ---- 5. the read position comes back on the right opcode ---------
    //  A distinct byte in a distinct position per lane, so a wrong lane
    //  and a wrong byte are different failures rather than both reading 0.
    rdpos0 = 24'h0000AA;
    rdpos1 = 24'h00BB00;
    rdpos2 = 24'hCC0000;
    rdpos3 = 24'h0000DD;

    spi_start(8'hd8);
    check("rdpos lane 0, byte 0", dout, 8'hAA);
    check("the read opcode claims MISO", dout_en, 1);
    spi_param(8'h00);
    check("rdpos lane 0, byte 1", dout, 8'h00);
    spi_param(8'h00);
    check("rdpos lane 0, byte 2", dout, 8'h00);

    spi_start(8'hd9);
    spi_param(8'h00);
    check("rdpos lane 1, byte 1", dout, 8'hBB);

    spi_start(8'hda);
    spi_param(8'h00);
    spi_param(8'h00);
    check("rdpos lane 2, byte 2", dout, 8'hCC);

    spi_start(8'hdb);
    check("rdpos lane 3, byte 0", dout, 8'hDD);
    check("the lane 3 opcode claims MISO", dout_en, 1);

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
