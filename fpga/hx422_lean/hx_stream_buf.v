`timescale 1 ns / 1 ns
// ============================================================
//  hx_stream_buf.v — the stream lanes (T9 rework, step 2).
//
//  Three 1,024-sample lanes of 16-bit audio that the ARM fills over SPI
//  and the queue filler reads. PSRAM is not involved, which is the whole
//  point: a PSRAM write costs an arbitration round trip per byte and the
//  bounce path measured 150 KB/s against the 176.4 two full-rate lanes
//  need (docs/t9-rework.md). A block RAM write has no handshake at all.
//
//  FOUR lanes, and the fourth is free. Three was the decision -- two force
//  an either/or, since stereo music takes both and leaves nothing for
//  triggered voice acting -- but a standalone fit showed three cost 8 M9K
//  rather than the 6 the bit total suggests. The address is 12 bits and the
//  fitter allocates the power of two, so 3,072 words occupy the same eight
//  blocks as 4,096. The fourth lane was already paid for; declining it
//  would have meant buying a lane and not having it.
//
//  So: stereo music on 0 and 1, and two independent voice or effect lanes.
//
//  THE WRITE POINTER IS THE HARDWARE. The MCU address auto-increments, so
//  the count of samples written is a by-product of writing rather than
//  something software has to publish. That deletes the whole relay the
//  old path needed -- the $2BA0 mailbox, the torn-read sequence protocol,
//  and the three cart bugs that came out of shuttling a pointer through
//  the 65816. The filler compares against wr_pos directly, in its own
//  clock domain, so there is nothing left to tear or go stale.
//
//  TWO PORTS AND NO MORE: the MCU writes, the filler reads. That is a true
//  dual-port M9K. A third address port would push all six blocks into
//  logic, which is exactly how the scratch RAM cost the core its fit
//  during bring-up.
//
//  Byte addressing on the write side, words on the read side. The ARM
//  streams bytes, so the low byte of a sample is held in a register and
//  the odd-address write commits the whole 16-bit word. That keeps the RAM
//  16 bits wide for the filler -- the same shape as q_ram -- instead of
//  making it read twice per sample. Bursts start on an even address, which
//  the arbiter does naturally because it works in whole samples.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stream_buf #(
  parameter integer LANE_SAMPLES = 1024,            // per lane, power of two
  parameter integer LANE_BYTES   = LANE_SAMPLES * 2
) (
  input             clk,
  input             rst,

  // ---- MCU side: byte writes at an auto-incrementing address ----------
  input             mcu_set_addr,                   // latch mcu_addr
  input      [12:0] mcu_addr,                       // byte address, 0..6143
  input             mcu_wr,                         // write mcu_data, then ++
  input      [7:0]  mcu_data,

  // ---- filler side: one sample, read combinationally from a register --
  input      [1:0]  f_lane,
  input      [9:0]  f_off,                          // sample within the lane
  output     [15:0] f_data,

  // ---- how far each lane has been written, in samples, ever-increasing -
  //  Absolute and monotonic, like the old guard: the filler takes the
  //  difference against its own position, and a difference is a distance
  //  rather than a comparison, so a wrap costs nothing.
  output reg [23:0] wr_pos0,
  output reg [23:0] wr_pos1,
  output reg [23:0] wr_pos2,
  output reg [23:0] wr_pos3
);

  localparam integer LANES = 4;                     // a power of two, see above
  localparam integer WORDS = LANES * LANE_SAMPLES;

  // The write address is the pointer. 13 bits of byte address split as
  // {lane[1:0], sample[9:0], byte_sel}, so the RAM word address is simply
  // the address with its low bit dropped -- and with four lanes those 13
  // bits address the buffer exactly, with nothing spare to decode.
  reg [12:0] wa = 13'd0;
  reg [7:0]  lo = 8'd0;                             // low byte, awaiting its pair

  wire [1:0]  wa_lane = wa[12:11];
  wire [11:0] wa_word = wa[12:1];
  wire        wa_odd  = wa[0];
  wire        commit  = mcu_wr & wa_odd;            // the write that lands a sample

  reg [15:0] ram [0:WORDS-1];
  reg [15:0] f_q;
  assign f_data = f_q;

  //  Four lanes and a 12-bit address, so every value of f_lane names a
  //  real lane and no read can fall outside the array. The guard that
  //  folded lane 3 to lane 0 is gone with the reason for it.
  wire [11:0] f_word = {f_lane, f_off};

  integer i;
  initial begin
    for (i = 0; i < WORDS; i = i + 1) ram[i] = 16'd0;
    f_q = 16'd0;
    //  The write positions MUST be initialised here and not left to rst.
    //  They are assigned only inside the clocked if (rst) / else, so with
    //  rst tied low they come up X and X + 1 stays X for ever -- the
    //  filler then reads f_wahead as X, never gets hungry, and a lane
    //  plays silence with nothing to show why. Found with a probe after
    //  the lane tests failed while the PSRAM head beside them passed.
    //
    //  This is the fourth time uninitialised state has cost this project a
    //  debugging session: the $2BA0 relay mailbox, .hx_isr_vars escaping
    //  crt0's .bss clear, and the staged leak across demos. A module
    //  should not depend on its instantiator remembering to pulse reset,
    //  so every register here now starts defined.
    wr_pos0 = 24'd0;
    wr_pos1 = 24'd0;
    wr_pos2 = 24'd0;
    wr_pos3 = 24'd0;
  end

  always @(posedge clk) begin
    // One write address and one read address: see the port note above.
    if (commit) ram[wa_word] <= {mcu_data, lo};
    f_q <= ram[f_word];
  end

  always @(posedge clk) begin
    if (rst) begin
      wa      <= 13'd0;
      lo      <= 8'd0;
      wr_pos0 <= 24'd0;
      wr_pos1 <= 24'd0;
      wr_pos2 <= 24'd0;
      wr_pos3 <= 24'd0;
    end else begin
      //  Explicit priority rather than relying on assignment order. The
      //  ARM spends a whole SPI transaction on one or the other, so the
      //  two never coincide in practice -- but "cannot happen" is worth
      //  writing as code when the alternative is a silent precedence.
      if (mcu_set_addr) begin
        wa <= mcu_addr;
      end else if (mcu_wr) begin
        if (!wa_odd) lo <= mcu_data;                // hold for the pair

        //  Wrap within the whole buffer, not within a lane: a burst that
        //  runs off the end of lane 0 continues into lane 1, which is what
        //  a flat byte address means. The ARM clamps its bursts at the
        //  lane boundary, and the bench checks that this does what it says
        //  rather than what the ARM happens to do.
        wa <= (wa == (LANES * LANE_BYTES - 1)) ? 13'd0 : (wa + 13'd1);

        if (commit) begin
          case (wa_lane)
            2'd0: wr_pos0 <= wr_pos0 + 24'd1;
            2'd1: wr_pos1 <= wr_pos1 + 24'd1;
            2'd2: wr_pos2 <= wr_pos2 + 24'd1;
            2'd3: wr_pos3 <= wr_pos3 + 24'd1;
          endcase
        end
      end
    end
  end

endmodule
