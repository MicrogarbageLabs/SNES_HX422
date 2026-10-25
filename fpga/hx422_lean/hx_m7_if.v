`timescale 1ns / 1ps
// ============================================================
//  hx_m7_if.v -- the mode 7 math unit (hx_m7.v, fpga/cores/m7) on the
//  SNES bus (lean core rev 0.48).
//
//  In banks with A22 = 0:
//    $3CC0-$3CDF  R/W  the unit's registers (hx_m7.v's byte index = A4-A0):
//                 $3CC0 W command (bit 0 POINT_AT, 1 TABLE, 2 PROJECT,
//                 3 PICK, 4 SINCOS, 5 ATAN2, 6 ROTATE, 7 LATCH),
//                 R status (bit 0 busy, bit 1 a newer table to latch;
//                 bit 7 is 0 here, 1 in a core built without the unit);
//                 $3CC1 points; $3CC2 x, $3CC4 y, $3CC6 z, $3CC8 yaw,
//                 $3CCA pitch, $3CCC focal, $3CCE centre line, $3CD0 far,
//                 $3CD2/4/6 in0-in2, $3CD8/A out0-out1, $3CDE out flags.
//                 Write 16-bit registers low byte first.
//    $34:6000-$67FF  R  the latched table image: four HDMA tables (M7A at
//                 +0, M7B +$200, M7C +$400, M7D +$600) and the frame's
//                 registers at +$7F4 (floor line, M7X, M7Y, M7HOFS, M7VOFS)
//    $34:6800-$6FFF  R/W  the point table (16 bytes a point: x, y, z, then
//                 sx, sy, scale, flags at +8); write it while idle
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_m7_if (
  input             clk,
  input      [23:0] addr_q,       // decode timing
  input             wr_end,
  input       [7:0] din,
  output            hit,
  output      [7:0] dout
);

  wire sysbank = ~addr_q[22];
  wire reg_hit = sysbank & (addr_q[15:5] == 11'h1E6);                  // $3CC0-$3CDF
  wire win     = sysbank & (addr_q[21:16] == 6'h34) & (addr_q[15:12] == 4'h6);
  wire tbl_hit = win & (addr_q[11] == 1'b0);
  wire pt_hit  = win & (addr_q[11] == 1'b1);
  assign hit = reg_hit | tbl_hit | pt_hit;

  // power-on reset for the engine: 15 clocks
  reg  [3:0] rcnt = 4'd0;
  wire       rst = ~&rcnt;
  always @(posedge clk) if (rst) rcnt <= rcnt + 4'd1;

  wire [7:0] reg_rd, tbl_rd, pt_rd;
  wire       busy;

  hx_m7 eng (
    .clk(clk), .rst(rst),
    .reg_we(wr_end & reg_hit), .reg_wa(addr_q[4:0]), .reg_wd(din),
    .reg_ra(addr_q[4:0]), .reg_rd(reg_rd),
    .tbl_latch(1'b0), .tbl_ra(addr_q[10:0]), .tbl_rd(tbl_rd),
    .pt_we(wr_end & pt_hit), .pt_wa(addr_q[10:0]), .pt_wd(din),
    .pt_ra(addr_q[10:0]), .pt_rd(pt_rd),
    .busy(busy)
  );

  assign dout = reg_hit ? reg_rd : tbl_hit ? tbl_rd : pt_rd;

endmodule
