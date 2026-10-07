`timescale 1 ns / 1 ns
// ============================================================
//  hx_stream_top.v -- synthesis wrapper for the stream lanes (T9 step 2).
//
//  Exists only so a standalone fit reports the cost of the pair as it will
//  be instantiated in main.v. The buffer alone would give the M9K number,
//  but the command decoder is what drives its ports, and synthesising a
//  RAM whose address never moves invites the fitter to simplify away the
//  thing being measured.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stream_top (
  input             clk,
  input             rst,

  input             cmd_ready,
  input             param_ready,
  input      [7:0]  cmd_data,
  input      [7:0]  param_data,
  input      [31:0] spi_byte_cnt,

  input      [1:0]  f_lane,
  input      [9:0]  f_off,
  output     [15:0] f_data,

  input      [23:0] rdpos0,
  input      [23:0] rdpos1,
  input      [23:0] rdpos2,
  input      [23:0] rdpos3,

  output     [23:0] wr_pos0,
  output     [23:0] wr_pos1,
  output     [23:0] wr_pos2,
  output     [23:0] wr_pos3,

  output     [7:0]  dout,
  output            dout_en
);

  wire        set_addr, wr;
  wire [12:0] addr;
  wire [7:0]  wdata;

  hx_stream_cmd cmd (
    .clk(clk), .rst(rst),
    .cmd_ready(cmd_ready), .param_ready(param_ready),
    .cmd_data(cmd_data), .param_data(param_data), .spi_byte_cnt(spi_byte_cnt),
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

endmodule
