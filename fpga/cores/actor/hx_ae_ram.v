`timescale 1ns / 1ps
// ============================================================
//  hx_ae_ram.v -- block RAMs for the actor engine (M9K on Cyclone IV)
//
//  hx_ae_sdp: one write port, one read port, read data registered (one
//  clock). Powers up zero. Forced to M9K: the lean core's aggressive-performance
//  mode otherwise builds the small ones from logic (~10k LE in rev 0.34's
//  first fit). The engine never reads an address on the clock
//  it writes it, so read-during-write behaviour doesn't matter.
//
//  hx_ae_tdp: port A reads and writes (the engine), port B only reads (the
//  SNES), each with registered read data.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_ae_sdp #(
  parameter W  = 8,
  parameter AW = 8
) (
  input               clk,
  input               we,
  input      [AW-1:0] wa,
  input       [W-1:0] wd,
  input      [AW-1:0] ra,
  output reg  [W-1:0] rd
);
  (* ramstyle = "M9K" *) reg [W-1:0] m [0:(1 << AW) - 1];
  integer k;
  initial begin
    for (k = 0; k < (1 << AW); k = k + 1) m[k] = {W{1'b0}};
    rd = {W{1'b0}};
  end
  always @(posedge clk) begin
    if (we) m[wa] <= wd;
    rd <= m[ra];
  end
endmodule

module hx_ae_tdp #(
  parameter W  = 8,
  parameter AW = 8
) (
  input               clk,
  input               we_a,
  input      [AW-1:0] a_a,
  input       [W-1:0] d_a,
  output reg  [W-1:0] q_a,
  input      [AW-1:0] a_b,
  output reg  [W-1:0] q_b
);
  (* ramstyle = "M9K" *) reg [W-1:0] m [0:(1 << AW) - 1];
  integer k;
  initial begin
    for (k = 0; k < (1 << AW); k = k + 1) m[k] = {W{1'b0}};
    q_a = {W{1'b0}};
    q_b = {W{1'b0}};
  end
  always @(posedge clk) begin
    if (we_a) m[a_a] <= d_a;
    q_a <= m[a_a];
  end
  always @(posedge clk) q_b <= m[a_b];
endmodule
