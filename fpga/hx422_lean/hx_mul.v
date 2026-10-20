`timescale 1 ns / 1 ns
// ============================================================
//  hx_mul.v — HX-422 hardware multiplier (rev 0.35): the multiply of the
//  T13 math unit, on its own.
//
//  Two 16-bit operands and their 32-bit product, unsigned and signed, in
//  fabric registers. There is no start bit and no busy flag: the products
//  are recomputed every clock from whatever the operands hold, two clocks
//  (21 ns) after a write. The 65816's next read is at least 4 CPU cycles
//  (~1 us) away, so a store and then a load always sees the new product.
//
//  Registers, $3C30-$3C3B in banks with A22 = 0:
//    $3C30-31  R/W  A, little-endian
//    $3C32-33  R/W  B
//    $3C34-37  R    A * B unsigned, 32 bit little-endian
//    $3C38-3B  R    A * B signed (two's complement), 32 bit little-endian
//  A 16-bit read at an odd offset gives a shifted product for free:
//    $3C35 = (A * B) >> 8 unsigned, $3C39 the same signed (8.8 fixed point);
//    $3C36 / $3C3A = the high word, (A * B) >> 16.
//
//  The two products are two 18x18 hardware multipliers (4 of the 112 9-bit
//  elements), operands registered in and products registered out, so they
//  close at 96 MHz with no logic between.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_mul (
  input             clk,          // CLK2, 96 MHz
  input      [23:0] addr_q,       // decoded SNES address (stock timing)
  input             wr_end,       // SNES write strobe rising edge
  input       [7:0] din,          // SNES data bus (for writes)
  output            reg_hit,      // $3C30-$3C3F: drive/accept the bus
  output reg  [7:0] dout
);

  assign reg_hit = ~addr_q[22] & (addr_q[15:4] == 12'h3C3);

  reg  [15:0] a = 16'd0, b = 16'd0;
  reg  [31:0] pu = 32'd0;
  reg  signed [31:0] ps = 32'sd0;

  always @(posedge clk) begin
    if (wr_end & reg_hit) begin
      case (addr_q[3:0])
        4'h0: a[7:0]  <= din;
        4'h1: a[15:8] <= din;
        4'h2: b[7:0]  <= din;
        4'h3: b[15:8] <= din;
        default: ;
      endcase
    end
    pu <= a * b;
    ps <= $signed(a) * $signed(b);
  end

  always @* begin
    case (addr_q[3:0])
      4'h0:    dout = a[7:0];
      4'h1:    dout = a[15:8];
      4'h2:    dout = b[7:0];
      4'h3:    dout = b[15:8];
      4'h4:    dout = pu[7:0];
      4'h5:    dout = pu[15:8];
      4'h6:    dout = pu[23:16];
      4'h7:    dout = pu[31:24];
      4'h8:    dout = ps[7:0];
      4'h9:    dout = ps[15:8];
      4'hA:    dout = ps[23:16];
      4'hB:    dout = ps[31:24];
      default: dout = 8'h00;
    endcase
  end

endmodule
