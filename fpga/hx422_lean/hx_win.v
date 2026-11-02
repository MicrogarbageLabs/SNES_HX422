`timescale 1 ns / 1 ns
// ============================================================
//  hx_win.v — HX-422 PSRAM window (rev 0.51).
//
//  The SNES map reaches the lower 8 MB of the cart's 16 MB. This picks which
//  2 MB the SNES sees at $E0-$FF, so the upper 8 MB becomes four more windows
//  the size of the one it starts on, and a switch is one register write:
//
//    $3CD0  R/W  bits 0-2, in banks with A22 = 0: PSRAM address bits 21-23
//                in the window
//                1  $200000, the range's own (the default)
//                4  $800000     5  $A00000     6  $C00000     7  $E00000
//
//  Anything else selects 1: 0 would show the ROM, writable, and 2 and 3 would
//  show what's already at $40-$7D. The HiROM mirrors in $20-$3F and $A0-$BF
//  aren't windowed, so they keep showing window 1.
//
//  Nothing but the 65816 is affected: the ARM, SD DMA and the mover use PSRAM
//  addresses, so they can reach any window whichever is selected.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_win (
  input             clk,          // CLK2, 96 MHz
  input      [23:0] addr_q,       // decoded SNES address (stock timing)
  input             wr_end,       // SNES write strobe rising edge
  input       [7:0] din,          // SNES data bus (for writes)
  output            reg_hit,      // $3CD0: drive/accept the bus
  output      [7:0] dout,
  output            in_window,    // addr_q is in $E0-$FF
  output reg  [2:0] top           // PSRAM address bits 21-23 there
);

  initial top = 3'b001;

  assign reg_hit   = ~addr_q[22] & (addr_q[15:0] == 16'h3CD0);
  assign dout      = {5'b00000, top};
  assign in_window = &addr_q[23:21];

  always @(posedge clk)
    if (wr_end & reg_hit)
      top <= din[2] ? din[2:0] : 3'b001;

endmodule
