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
//  TWO lanes, which is a power of two and therefore the cheap case: 2,048
//  words of 16 bits is 4 M9K, where three or four lanes both cost 8. The
//  fitter allocates the power-of-two depth the address width implies, so
//  anything between three and four rounds up to 4,096 words.
//
//  Two is also all the ARM can feed. A lane absorbs the ARM's service
//  jitter, not SD latency -- that is the ARM SRAM ring behind it, and at
//  12 KB a lane (139 ms) two rings take 24 KB of the 40.2 KB free. Four
//  would need 48 KB, which does not exist. Since the MCU write path is the
//  only writer a lane has, a lane with no ring behind it cannot be fed at
//  all: it would be unused address space rather than latent capability.
//
//  So: stereo music on lanes 0 and 1, or mono music on one and triggered
//  voice acting on the other. Going back to four is a bounded edit if a
//  non-SD writer ever appears, and 4 M9K is worth more to the engines
//  still to be built.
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
  input      [11:0] mcu_addr,                       // byte address, 0..4095
  input             mcu_wr,                         // write mcu_data, then ++
  input      [7:0]  mcu_data,

  // ---- filler side: one sample, read combinationally from a register --
  input             f_lane,
  input      [9:0]  f_off,                          // sample within the lane
  output     [15:0] f_data,

  // ---- how far each lane has been written, in samples, ever-increasing -
  //  Absolute and monotonic, like the old guard: the filler takes the
  //  difference against its own position, and a difference is a distance
  //  rather than a comparison, so a wrap costs nothing.
  //  Zero one lane's write pointer. Needed because the ARM's lane_wr and
  //  the filler's f_off both restart at zero when a lane is reopened and a
  //  voice is retriggered, while this counter does not -- and all three are
  //  compared against each other. Without it the second play of a stream
  //  computed in_lane from two different origins, read a permanently full
  //  lane and never wrote again.
  input             mcu_rst_wr,
  input             mcu_rst_lane,
  output reg [23:0] wr_pos0,
  output reg [23:0] wr_pos1
);

  localparam integer LANES = 2;                     // a power of two, see above
  localparam integer WORDS = LANES * LANE_SAMPLES;

  // The write address is the pointer. 12 bits of byte address split as
  // {lane, sample[9:0], byte_sel}, so the RAM word address is simply the
  // address with its low bit dropped, and those 12 bits address the buffer
  // exactly with nothing spare to decode.
  reg [11:0] wa = 12'd0;
  reg [7:0]  lo = 8'd0;                             // low byte, awaiting its pair

  wire        wa_lane = wa[11];
  wire [10:0] wa_word = wa[11:1];
  wire        wa_odd  = wa[0];
  wire        commit  = mcu_wr & wa_odd;            // the write that lands a sample

  reg [15:0] ram [0:WORDS-1];
  reg [15:0] f_q;
  assign f_data = f_q;

  //  One lane bit and ten offset bits address the array exactly, so no
  //  read can fall outside it and no guard is needed.
  wire [10:0] f_word = {f_lane, f_off};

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
  end

  always @(posedge clk) begin
    // One write address and one read address: see the port note above.
    if (commit) ram[wa_word] <= {mcu_data, lo};
    f_q <= ram[f_word];
  end

  always @(posedge clk) begin
    if (rst) begin
      wa      <= 12'd0;
      lo      <= 8'd0;
      wr_pos0 <= 24'd0;
      wr_pos1 <= 24'd0;
    end else begin
      //  Explicit priority rather than relying on assignment order. The
      //  ARM spends a whole SPI transaction on one or the other, so the
      //  two never coincide in practice -- but "cannot happen" is worth
      //  writing as code when the alternative is a silent precedence.
      //  Ahead of the address and the write, because a reset and a burst
      //  for the same lane in one transaction would otherwise race.
      if (mcu_rst_wr) begin
        if (mcu_rst_lane) wr_pos1 <= 24'd0;
        else              wr_pos0 <= 24'd0;
      end else if (mcu_set_addr) begin
        wa <= mcu_addr;
      end else if (mcu_wr) begin
        if (!wa_odd) lo <= mcu_data;                // hold for the pair

        //  Wrap within the whole buffer, not within a lane: a burst that
        //  runs off the end of lane 0 continues into lane 1, which is what
        //  a flat byte address means. The ARM clamps its bursts at the
        //  lane boundary, and the bench checks that this does what it says
        //  rather than what the ARM happens to do.
        wa <= (wa == (LANES * LANE_BYTES - 1)) ? 12'd0 : (wa + 12'd1);

        if (commit) begin
          if (wa_lane) wr_pos1 <= wr_pos1 + 24'd1;
          else         wr_pos0 <= wr_pos0 + 24'd1;
        end
      end
    end
  end

endmodule
