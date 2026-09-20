`timescale 1 ns / 1 ns
// ============================================================
//  hx_eng_psram.v — the copy engine's PSRAM accesses (T5).
//
//  One 16-bit word per request, with the same cycle length the MCU slots
//  use. The engine holds the bus while it runs, as the SD DMA does.
//
//  Byte lanes, as the rest of the core has them: byte P with P[0] = 0 is
//  ROM_DATA[15:8] and P[0] = 1 is ROM_DATA[7:0]. The engine works in
//  words whose low byte is the even address, so both directions swap.
//
//  It lives in its own module so the handshake, the lane mapping and the
//  cycle timing can be simulated against a PSRAM model (tb/hx_eng_psram_tb.v);
//  as inline logic in main.v none of that was testable.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_eng_psram #(
  parameter [3:0] CYCLE_LEN = 4'd7
) (
  input             clk,
  input             blocked,       // something with higher priority owns PSRAM
  // engine side
  input             req,
  input             we,
  input      [15:0] wdata,
  output reg [15:0] rdata,
  output reg        ack,
  // PSRAM side
  output reg        active,        // drive the address mux from the engine
  input      [15:0] rom_data_in,   // ROM_DATA as read
  output     [15:0] rom_data_out,  // what to drive when writing
  output            rom_we_n
);

  localparam E_IDLE = 2'd0, E_RUN = 2'd1, E_ACK = 2'd2;
  reg [1:0] st = E_IDLE;
  reg [3:0] delay;

  initial begin
    active = 1'b0;
    ack    = 1'b0;
    rdata  = 16'h0000;
  end

  always @(posedge clk) begin
    ack <= 1'b0;
    case (st)
      E_IDLE: if (req & ~blocked) begin
                active <= 1'b1;
                delay  <= CYCLE_LEN;
                st     <= E_RUN;
              end
      E_RUN:  if (delay == 0) begin
                rdata  <= {rom_data_in[7:0], rom_data_in[15:8]};
                active <= 1'b0;
                ack    <= 1'b1;
                st     <= E_ACK;
              end else begin
                delay <= delay - 4'd1;
              end
      E_ACK:  if (~req) st <= E_IDLE;        // one access per request
      default: st <= E_IDLE;
    endcase
  end

  assign rom_data_out = {wdata[7:0], wdata[15:8]};

  // The write strobe sits INSIDE the access, never at its edges: the
  // address is set up for a cycle before it falls and the data is held
  // for a cycle after it rises. Asserting it for the whole access (and
  // dropping address, data and strobe together) writes nothing reliably,
  // and a strobe that is already low while the address changes writes to
  // whatever address went before — including the game's code in PSRAM.
  // The stock MCU slots do the same thing by driving data one state
  // longer than MCU_WE_HIT.
  assign rom_we_n = ~(active & we & (delay != CYCLE_LEN) & (delay != 4'd0));

endmodule
