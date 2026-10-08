`timescale 1 ns / 1 ps
// hx_mcu_tb.v -- the stream-lane SPI commands in mcu_cmd.v (G3), driven at
// the byte interface spi.v presents (cmd_ready on byte 1, param_ready on
// each later byte, spi_byte_cnt counting from 1), and read back the way
// the ARM sees it: the byte loaded into spi_data_out is the one it clocks
// out during the NEXT byte.
//   $C4|lane, b19:16, b15:8, b7:0   publish a lane's write index
//   $C8|lane, then 3 reads          the lane's read index, latched at byte 1
module hx_mcu_tb;
  reg clk = 0;
  always #5.208 clk = ~clk;

  reg         cmd_ready = 0, param_ready = 0;
  reg  [7:0]  cmd_data = 0, param_data = 0;
  reg  [31:0] byte_cnt = 0;
  reg  [19:0] rd0 = 20'h12345, rd1 = 20'h6789A;
  wire [7:0]  spi_out;
  wire        we, lane;
  wire [19:0] val;
  wire        mw_we;
  wire [18:0] mw_addr;
  wire [7:0]  mw_data;
  integer     mw_n = 0, mw_bad = 0;
  always @(posedge clk) if (mw_we) begin
    if (mw_addr !== 19'h4FFFE + mw_n || mw_data !== (8'h90 + mw_n)) mw_bad = mw_bad + 1;
    mw_n = mw_n + 1;
  end
  integer     fails = 0;
  reg  [7:0]  b1, b2, b3;
  integer     k;

  mcu_cmd dut (
    .clk(clk), .cmd_ready(cmd_ready), .param_ready(param_ready),
    .cmd_data(cmd_data), .param_data(param_data),
    .mcu_rq_rdy(1'b1), .mcu_data_in(8'd0), .spi_data_out(spi_out),
    .spi_byte_cnt(byte_cnt), .spi_bit_cnt(3'd0),
    .SD_DMA_STATUS(1'b0), .SD_DMA_NEXTADDR(1'b0), .SD_DMA_SRAM_DATA(8'd0), .SD_DMA_SRAM_WE(1'b1),
    .str_wr_we(we), .str_wr_lane(lane), .str_wr_val(val), .str_rd0(rd0), .str_rd1(rd1),
    .mw_we(mw_we), .mw_addr(mw_addr), .mw_data(mw_data),
    .DAC_STATUS(1'b0), .MSU_STATUS(8'd0), .msu_addressrq(32'd0), .msu_trackrq(16'd0),
    .msu_volumerq(8'd0), .snes_sysclk(1'b0), .snescmd_data_in(8'd0));

  task cmd(input [7:0] c);
    begin
      @(negedge clk); cmd_data = c; byte_cnt = 1; cmd_ready = 1;
      @(negedge clk); cmd_ready = 0;
      repeat (4) @(negedge clk);
    end
  endtask
  task param(input [31:0] n, input [7:0] d, output [7:0] out_before);
    begin
      out_before = spi_out;                // what the ARM clocks in during this byte
      @(negedge clk); byte_cnt = n; param_data = d; param_ready = 1;
      @(negedge clk); param_ready = 0;
      repeat (4) @(negedge clk);
    end
  endtask

  integer pulses = 0;
  always @(posedge clk) if (we) pulses = pulses + 1;

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  initial begin
    repeat (4) @(negedge clk);
    // ---- publish 0xABCDE on lane 1 ----
    cmd(8'hC5);
    param(2, 8'h0A, b1);
    check("no publish before the last byte", pulses, 0);
    param(3, 8'hBC, b1);
    param(4, 8'hDE, b1);
    check("one publish pulse", pulses, 1);
    check("published lane", lane, 1);
    check("published value", val, 20'hABCDE);
    // ---- and lane 0 ----
    cmd(8'hC4);
    param(2, 8'h01, b1); param(3, 8'h23, b1); param(4, 8'h45, b1);
    check("lane 0 publish", {lane, val}, {1'b0, 20'h12345});

    // ---- read lane 0's index; it moves mid-read, the bytes must not tear ----
    cmd(8'hC8);
    rd0 = 20'h54321;                       // the mixer moves on after byte 1
    param(2, 8'hFF, b1);                    // ARM clocks out a dummy, reads b1
    param(3, 8'hFF, b2);
    param(4, 8'hFF, b3);
    check("read index, latched at the command", {b1, b2, b3}, 24'h012345);
    // ---- lane 1 ----
    cmd(8'hC9);
    param(2, 8'hFF, b1); param(3, 8'hFF, b2); param(4, 8'hFF, b3);
    check("lane 1 read index", {b1, b2, b3}, 24'h06789A);

    // ---- $CC: a burst to the second bus, crossing a 64 KB line ----
    cmd(8'hCC);
    param(2, 8'h04, b1); param(3, 8'hFF, b1); param(4, 8'hFE, b1);
    check("no write before the first data byte", mw_n, 0);
    for (k = 0; k < 5; k = k + 1) param(5 + k, 8'h90 + k[7:0], b1);
    check("five burst writes", mw_n, 5);
    check("each at the next address, with its byte", mw_bad, 0);

    if (fails == 0) $display("PASS hx_mcu: stream lanes publish and read back over SPI, untorn; \$CC bursts");
    else            $display("FAIL hx_mcu: %0d", fails);
    $finish;
  end
endmodule
