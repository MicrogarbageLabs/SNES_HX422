`timescale 1 ns / 100 ps
// sram_model.v -- the second bus's SRAM for the benches: 512 KB, 8-bit, with
// the timing enforced. On a violation it returns or stores a DEFINITE wrong
// byte, never X: an X compares as "not unequal" in the RTL's != and would let
// a broken access pass.
//
// Timing (assumed, a typical 45 ns async SRAM plus ~8 ns of pads and board):
//   read: data valid TAA after the address reaches the pins and TOE after OE
//   write: WE low >= TWP; address settled TAS before WE falls and unchanged
//          until after it rises; data settled TDW before WE rises and still
//          driven after it (releasing it on the same edge is a race)
// With those, L = 6 is the shortest access that works. The cart measured 4
// (G0), so this model is deliberately pessimistic.

module sram_model (
  input      [18:0] addr,
  input             we_n,
  input             oe_n,
  input      [7:0]  d_in,         // what the FPGA drives, valid when it drives
  input             d_drive,
  output reg [7:0]  dq
);
  parameter real TAA = 53.0, TOE = 20.0, TWP = 35.0, TAS = 1.0, TDW = 25.0;

  reg  [7:0] mem [0:524287];
  reg [18:0] stuck_mask = 19'd0;          // address lines the test ties low
  wire [18:0] ea = addr & ~stuck_mask;

  realtime t_addr = 0, t_oe = 0, t_wf = 0, t_data = 0, t_und = 0;
  integer  violations = 0;

  always @(addr)   t_addr = $realtime;
  always @(d_in)   t_data = $realtime;
  always @(negedge oe_n) t_oe = $realtime;
  reg fell = 1'b0;                        // a real pulse, not power-up's X -> 1
  always @(negedge we_n) begin t_wf = $realtime; fell = 1'b1; end
  always @(negedge d_drive) t_und = $realtime;

  always @(posedge we_n) if (fell) begin : wr
    realtime t_rise;
    reg ok;
    fell = 1'b0;
    t_rise = $realtime;
    #0.1;                                 // let same-edge address/data changes land
    ok = (t_rise - t_wf >= TWP)           // pulse wide enough
       & (t_addr <= t_wf - TAS)           // address settled before the fall, unchanged since
       & (t_data <= t_rise - TDW)         // data settled before the rise, unchanged since
       & (d_drive | (t_und > t_rise));    // the FPGA still drove the data after the rise
    if (!ok) begin
      violations = violations + 1;
      if (violations <= 3) $display("model: write violation at %0t: pulse %0t addr-settle %0t data-settle %0t drive %b und %0t", $realtime, t_rise - t_wf, t_wf - t_addr, t_rise - t_data, d_drive, t_und);
    end
    mem[ea] = ok ? d_in : (d_in ^ 8'h5A);
  end

  always #1 begin
    if (!oe_n && we_n && !d_drive)
      dq = (($realtime - t_addr >= TAA) && ($realtime - t_oe >= TOE)) ? mem[ea] : (mem[ea] ^ 8'hC3);
    else
      dq = 8'hFF;                         // nobody driving: a pull-up, not X
  end

  integer i;
  initial for (i = 0; i < 524288; i = i + 1) mem[i] = 8'h00;
endmodule
