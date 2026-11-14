`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_window.v -- the window the frame's map covers, in tiles of 16 cells (emu/r3d_front.h: r3f_vismap's
//  bounds): the base reach rounded out to whole large tiles (4 x 4: the world's tf / t), the pines' reach
//  (D16), the bodies' reach. All ends inclusive. Combinational: it is read once a frame.
//
//  Widths, trimmed to what the world needs: cells in 13 bits signed (|x| < 4096: the world's 2048 cells, the
//  gather's centre past the seam, the far reach of 512 and 16 of margin all fit); the pines' reach in 10 bits
//  (cells: LOOP16 < 16384); tiles in 10 bits signed; the window at most 127 tiles a side (its size's 7 bits).
//  The floor of a cell sum to tiles is its bits 12..4 (a tile is 16 cells), sign-extended.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_window (
  input  signed [12:0]  gx, gz, far, cx, cz,          // cells
  input         [9:0]   rr,                           // the pines' reach, cells (LOOP16 / 16)
  input                 d16,                          // the frame has pines
  output signed [9:0]   w_tx0, w_tx1, w_tz0, w_tz1,   // the window, tiles, inclusive
  output        [6:0]   w_gw, w_gh                    // its size, tiles
);
  wire signed [12:0] rr13 = $signed({3'd0, rr});

  // the cell sums, 13 bits each
  wire signed [12:0] gxm = gx - far - 13'sd16;        // the base reach, one tile of margin each side
  wire signed [12:0] gxp = gx + far + 13'sd16;
  wire signed [12:0] gzm = gz - far;
  wire signed [12:0] gzp = gz + far;
  wire signed [12:0] cxm = cx - far;                  // the bodies' reach
  wire signed [12:0] cxp = cx + far;
  wire signed [12:0] czm = cz - far;
  wire signed [12:0] czp = cz + far;
  wire signed [12:0] pxm = cx - rr13;                 // the pines' reach
  wire signed [12:0] pxp = cx + rr13;
  wire signed [12:0] pzm = cz - rr13;
  wire signed [12:0] pzp = cz + rr13;

  // the tiles: the base reach, then rounded out to whole large tiles (a multiple of 4)
  wire signed [9:0] t_x0 = $signed(gxm[12:4]);
  wire signed [9:0] t_x1 = $signed(gxp[12:4]);
  wire signed [9:0] t_z0 = $signed(gzm[12:4]);
  wire signed [9:0] t_z1 = $signed(gzp[12:4]);
  wire signed [9:0] b_x0 = t_x0 & ~10'sd3;
  wire signed [9:0] b_x1 = t_x1 | 10'sd3;
  wire signed [9:0] b_z0 = t_z0 & ~10'sd3;
  wire signed [9:0] b_z1 = t_z1 | 10'sd3;

  // the pines' tiles (D16 only), the bodies' tiles
  wire signed [9:0] p_x0 = $signed(pxm[12:4]);
  wire signed [9:0] p_x1 = $signed(pxp[12:4]);
  wire signed [9:0] p_z0 = $signed(pzm[12:4]);
  wire signed [9:0] p_z1 = $signed(pzp[12:4]);
  wire signed [9:0] d_x0 = $signed(cxm[12:4]);
  wire signed [9:0] d_x1 = $signed(cxp[12:4]);
  wire signed [9:0] d_z0 = $signed(czm[12:4]);
  wire signed [9:0] d_z1 = $signed(czp[12:4]);

  // the reach: the base, widened by the pines, then by the bodies
  wire signed [9:0] e_x0 = (d16 && (p_x0 < b_x0)) ? p_x0 : b_x0;
  wire signed [9:0] e_x1 = (d16 && (p_x1 > b_x1)) ? p_x1 : b_x1;
  wire signed [9:0] e_z0 = (d16 && (p_z0 < b_z0)) ? p_z0 : b_z0;
  wire signed [9:0] e_z1 = (d16 && (p_z1 > b_z1)) ? p_z1 : b_z1;

  assign w_tx0 = (d_x0 < e_x0) ? d_x0 : e_x0;
  assign w_tx1 = (d_x1 > e_x1) ? d_x1 : e_x1;
  assign w_tz0 = (d_z0 < e_z0) ? d_z0 : e_z0;
  assign w_tz1 = (d_z1 > e_z1) ? d_z1 : e_z1;
  assign w_gw  = w_tx1 - w_tx0 + 10'sd1;
  assign w_gh  = w_tz1 - w_tz0 + 10'sd1;

endmodule
