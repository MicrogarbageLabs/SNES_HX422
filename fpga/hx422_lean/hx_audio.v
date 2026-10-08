`timescale 1 ns / 1 ns
// ============================================================
//  hx_audio.v — the mixer, its sample queues and the queue filler (T8).
//
//  HX-421 let the mixer read PSRAM directly, one access per sample it
//  needed, scheduled on the SNES's free cycles. That is not available
//  here: T6 established that an engine access while the 65816 executes
//  from PSRAM kills the CPU on this core, whatever the slot rule (see
//  bringup.md). So the mixer never touches PSRAM. It reads a block-RAM
//  queue per channel, and a filler tops those queues up from PSRAM only
//  while the 65816 has yielded the bus.
//
//  That inverts the usual worry. The mixer runs continuously and cannot
//  wait for anything; the filler runs in bursts whenever a window opens,
//  and the queues carry the gap. A queue holds about 1.4 frames, so one
//  refill window per frame is enough, and there are two: the release,
//  and the vblank handler, which executes from the ISR block in fabric
//  and so leaves PSRAM free even when a lagging game skips its release.
//
//  Queues: 1,024 samples for channels 0 and 1 (44.1 kHz stream lanes,
//  23 ms), 512 for the rest (22.05 kHz, 23 ms). 9,216 words, 18 M9K.
//
//  Registers, $3C30-$3C4F in banks with A22 = 0. The per-channel block
//  addresses whichever channel $3C41 selects:
//    $3C30-32  source, PSRAM byte address of sample 0
//    $3C33-35  length in samples
//    $3C36-39  step, the 32-bit fraction: 2^32 * source rate / 46875
//    $3C3A     step, integer part (0 unless pitched up an octave or more)
//    $3C3B     volume        $3C3C  pan left     $3C3D  pan right
//    $3C3E     flags: bit 0 cubic, bit 1 mute
//    $3C3F     write 1 to start this channel, 0 to stop it
//    $3C40     control: bit 0 = the mixer feeds the DAC, not the tone
//    $3C41     channel select, 0-15
//    $3C42     headroom shift (defaults to 2: room for four loud voices)
//    $3C43     write 1 to reset the whole audio block: every channel
//              inactive, every voice released, the mixer off the DAC and
//              the counters zeroed. Self-clearing, takes a few cycles.
//              A game calls this before it sets any voice up. It is the
//              reliable way to start from silence -- more so than the
//              core's own reset detection, which depends on how long the
//              console holds the CPU clock.
//    $3C44-45  underruns, $3C46-47 filler accesses, $3C48-49 playing mask
//    $3C57     voices allowed at once, 1-16 (0 or more than 16 means 16)
//    $3C5A-5C  the underrun guard for channels 0-3: how many samples the
//              ARM has written into this channel's ring, absolute, written
//              low byte first and committed on $3C5C
//    $3C5E-5F  starts refused because that cap was reached
//    $3C60-62  how many samples the FILLER has taken from the channel
//              selected by $3C41, absolute. This is what the ARM's arbiter
//              compares its own written count against, because what it must
//              not overwrite is whatever the filler has not collected yet.
//              It is NOT a playback cursor: the filler runs ahead to keep
//              the queue full, so it leads what the listener hears by up to
//              the queue depth -- about 23 ms at 22 kHz.
//    $3C63     bit 0: the above is valid. Selecting a channel clears it and
//              the filler sets it when it next passes, which takes a filler
//              round. Read it before trusting $3C60: a stale count that
//              reads high makes a refill look unnecessary and starves the
//              stream.
//    $3C4A-4B  the last frame the mixer produced, left, and $3C4C-4D right
//    $3C4E-4F  frames rendered, so a stalled mixer is visible from the ROM
//
//  Those last three exist to tell silences apart on the cart: no fills
//  means the filler never got a window, no frames means the DAC's tick
//  never arrived, and frames with a flat output means the mixer has
//  nothing to play. Guessing between those from a quiet television is
//  what costs days.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_audio #(
  parameter integer N   = 16,
  parameter integer CHW = 4
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,
  output            areg_hit,
  output reg  [7:0] dout,

  // ---- the 65816 has parked: PSRAM is free (hx_sys $3C02) ----
  input             yield,

  //  ---- the stream lanes (hx_stream_buf) ----
  //  One read address out, one sample back, and each lane's write position
  //  so the filler can see how far the ARM has got. No arbitration: the
  //  lanes are block RAM with the filler on its own port.
  output            str_lane,
  output      [9:0] str_off,
  input      [15:0] str_data,
  input      [23:0] str_wrpos0,
  input      [23:0] str_wrpos1,
  //  How far the filler has consumed each lane, in samples, absolute and
  //  ever-increasing -- the mirror of wr_pos, and what the ARM subtracts
  //  from its own write count to see how much room is free. Per LANE and
  //  not per channel, because the ARM fills lanes and knows nothing about
  //  which channel is playing one.
  output reg [23:0] str_rdpos0,
  output reg [23:0] str_rdpos1,

  // ---- the console has been reset, or has no clock ----
  //  Audio is the one engine that keeps running with nobody driving it, so
  //  it is the one that has to be silenced here. Without this a voice from
  //  the last run carries on through a reset: still playing, still eating
  //  refill bandwidth, still counting underruns, before the ROM that comes
  //  up has asked for anything.
  input             snes_dead,

  // ---- PSRAM client port (through hx_psram_arb) ----
  output            psram_req,
  output            psram_we,
  output     [23:0] psram_addr,
  output     [15:0] psram_wdata,
  input      [15:0] psram_rdata,
  input             psram_ack,

  // ---- to the DAC ----
  input             sample_req,        // one pulse per mixer frame, 46.875 kHz
  output            mix_en,
  output reg signed [15:0] mix_l,
  output reg signed [15:0] mix_r
);

  // ---- register decode ----
  wire sysbank  = ~addr_q[22];
  wire chan_hit = sysbank & (addr_q[15:4] == 12'h3C3);   // $3C30-$3C3F
  wire glob_hit = sysbank & (addr_q[15:4] == 12'h3C4);   // $3C40-$3C4F
  wire diag_hit = sysbank & (addr_q[15:4] == 12'h3C5);   // $3C50-$3C5F
  wire strm_hit = sysbank & (addr_q[15:4] == 12'h3C6);   // $3C60-$3C6F
  assign areg_hit = chan_hit | glob_hit | diag_hit | strm_hit;

  wire [3:0] reg_a = addr_q[3:0];
  wire chan_wr = wr_end & chan_hit;
  wire glob_wr = wr_end & glob_hit;
  wire diag_wr = wr_end & diag_hit;

  reg [CHW-1:0] r_chsel   = 0;
  reg     [7:0] r_ctrl    = 8'h00;
  reg     [3:0] r_headroom = 4'd2;

  // A reset asked for by the 65816 ($3C43), held a few cycles so it reaches
  // the mixer and both state machines, then clearing itself.
  reg     [3:0] soft_rst = 0;
  wire          aud_rst  = snes_dead | (soft_rst != 0);
  assign mix_en = r_ctrl[0];

  // Shadows of the selected channel's mixer fields. Only the selected
  // channel's are live: every byte written pushes its whole field into the
  // mixer's config RAM, so the shadows never have to agree across channels.
  reg [31:0] s_step_lo = 0;
  reg  [7:0] s_step_hi = 0;
  reg  [7:0] s_vol = 8'hFF, s_panl = 8'hFF, s_panr = 8'hFF, s_flags = 8'h00;

  // volume and pan arrive as 0-255 and the mixer wants q15, with 255
  // meaning exactly unity so its unity-bypass path is taken
  function [31:0] q15; input [7:0] v;
    q15 = (v == 8'hFF) ? 32'd32767 : {17'd0, v, 7'd0};
  endfunction

  // ---- filler state ----
  reg [23:0] f_src = 0, f_len = 0;                   // written into fs_ram
  //  A streamed voice is a chain: a head the game loaded, then a ring the
  //  ARM keeps filling, and at a loop point a second head and ring. Four
  //  segments is where that number comes from. Indexed {ch, seg}.
  //
  //  The flag bit is MORE, not LAST, so that zero means "one segment" and
  //  every voice written the T8 way keeps working untouched.
  //  ONE RAM, not three. All three fields are written together in a single
  //  cycle at {ch, seg} and read together in a single cycle at {ch, seg},
  //  so they were separate arrays only by habit -- and that habit cost
  //  3 M9K to hold 3,200 bits, because a RAM that does not fill a block
  //  still occupies a whole one. fs_flg was the worst offender in the
  //  design: 192 bits sitting in a 9,216-bit block. Merged, 64 x 51 bits
  //  fits in one block and frees two.
  //
  //      fs_ram[{ch,seg}] = { flg[2:0], len[23:0], src[23:0] }
  //
  //  One write address and one read address, which is what keeps this a
  //  true dual-port M9K. Adding a third address port would push all of it
  //  into logic -- the mistake that cost the core its fit when the scratch
  //  RAM did it during bring-up.
  //
  //  Flags are bit0 ring, bit1 more, bit2 loop, bit3 source-is-stream-BRAM.
  //
  //  Bit 3 is what makes the head/body seam free. A streamed voice is
  //  segment 0 in PSRAM (the primed head, covering the ARM's cold start)
  //  and segment 1 in a stream lane, and because the source is chosen PER
  //  SEGMENT the filler crosses that seam on the same chain logic it
  //  already uses. Nothing special happens at the join.
  //
  //  Two ways to repeat, because they serve different things. A RING is
  //  filled by the ARM and wraps by MASK, so its length must be a power of
  //  two -- that is what keeps the source offset counting absolute samples,
  //  which is the number the underrun guard compares against. A LOOP is
  //  resident in PSRAM with nobody filling it, so it needs no guard and can
  //  wrap by comparison at any length. Requiring a musical loop body to be
  //  65,536 samples long to satisfy a mask would be absurd.
  localparam integer FS_W = 52;                      // 4 flag + 24 len + 24 src
  reg [FS_W-1:0] fs_ram [0:N*4-1];
  reg [FS_W-1:0] fs_q;                               // its registered output
  reg  [1:0] fg_ram [0:N-1];                         // current segment per channel
  //  The queue position at which a voice ran out of source. The release
  //  needs a fixed end point: the catch-up pins f_pos to the drain on every
  //  visit of a starved channel, so a test of "drain has passed f_pos" is
  //  chasing a value that moves with it and never fires.
  reg [23:0] fe_ram [0:N-1];
  reg [N-1:0] f_play = 0;                            // the filler is feeding it
  reg [23:0] fp_ram [0:N-1];                         // queue position per channel
  //  Where the CURRENT segment started, in queue positions. Not the source
  //  offset itself: f_off = f_pos - fd_ram[ch], and that difference only
  //  changes at a seam or a trigger. Storing the offset directly meant
  //  writing a 16 x 24 register array on every single sample fetched, and
  //  the segment-length RAM read decided that write in the same cycle --
  //  three logic levels but 3.9 ns of routing into a duplicated register,
  //  which is what actually missed 96 MHz. Stored this way the array is
  //  written once per segment instead of once per sample.
  reg [23:0] fd_ram [0:N-1];
  //  The selected channel's filler position, for $3C60. Latched by the
  //  filler as it passes that channel, NOT muxed out of the arrays on
  //  demand: reading fp_ram[r_chsel] - fd_ram[r_chsel] directly meant two
  //  more sixteen-way 24-bit muxes, and measured 560 LE -- 3.6% of the
  //  device for one subtraction. The filler already holds both values in
  //  plain registers for the channel it is visiting, and it visits all
  //  sixteen in microseconds, which is far faster than the ARM can read
  //  this over SPI.
  reg [23:0] r_rdpos;
  //  The latch is only meaningful once the filler has passed the selected
  //  channel, which takes a filler round -- microseconds, far less than the
  //  ARM needs to read it over SPI, but not instant. Reading before then
  //  returns the PREVIOUS channel's count, and that is dangerous in a way
  //  worth a bit of hardware to prevent: a count that reads high makes the
  //  arbiter believe the ring is full, so it stops refilling and the stream
  //  starves. So selecting a channel invalidates this, and the filler
  //  validates it when it next passes. Poll $3C63 bit 0 before trusting
  //  $3C60.
  reg        rdpos_valid = 1'b0;
  reg [N-1:0] f_done = 0;                            // the whole span is queued
  //  How many voices may sound at once. The filler is shared, so going over
  //  what the refill window can carry does not cost the extra voice -- it
  //  costs ALL of them, every one breaking up together. A cap turns that
  //  into the one thing a game can reason about: this many voices are
  //  clean, and the next start does not happen. What it refused is counted,
  //  so the number can be tuned against a real frame rather than guessed.
  reg  [4:0] r_maxvoices = 5'd16;
  reg [15:0] drops = 0;
  //  The underrun guard. The ARM publishes how far it has filled each
  //  stream ring; the filler never reads past it. Without it a stalled ARM
  //  does not go quiet -- it replays whatever the ring still holds, which
  //  is the last few seconds of the same track, and the fault sounds like
  //  a stutter instead of a fault. With it the voice goes silent and the
  //  underrun counter says so.
  //
  //  Four slots, for channels 0-3: those are the stream lanes in the
  //  channel plan, and a one-shot plays from a span the game already has
  //  whole. Guarding all sixteen would cost four times the registers to
  //  protect voices that cannot underrun this way.
  reg [23:0] fg_guard [0:3];
  reg  [3:0] guard_en = 4'd0;      // a slot counts only once the ARM writes it
  reg [15:0] s_guard = 16'd0;      // the low two bytes, waiting for the third
  reg [N-1:0] f_started = 0;                         // the mixer is inside this span
  reg  [2:0] f_lead [0:N-1];                         // samples queued since a start
  reg  [1:0] st_flags [0:N-1];                       // cubic/mute, kept for the start
  reg  [1:0] r_segsel = 2'd0;                        // $3C41 bits 5:4

  // bring-up: what the filler is thinking (read at $3C50-$3C5F)
  reg [15:0] requests = 0;                 // times it asked PSRAM for a sample
  //  Every time the F_DEC clamp has to pull a lane's read head back to the
  //  write pointer, it DISCARDS whatever the mixer had queued past that
  //  point. That is a dropped fragment of audio, which is what a pop
  //  sounds like -- so the pops are countable rather than a matter of
  //  opinion, and a figure that stays still means the popping is something
  //  else entirely.
  reg [15:0] clamps = 0;
  reg [15:0] d_pos = 0, d_drain = 0;       // the last playing channel's two pointers
  reg  [7:0] d_state = 0;                  // {channel, state}
  reg [15:0] yield_us = 0;                 // microseconds the CORE saw yield high
  reg  [6:0] us_div = 0;

  //  How many voices are playing, for the admission test. Written as a
  //  balanced tree and then registered, both on purpose. The obvious loop
  //  -- count = count + f_play[i] for each i -- reads fine and synthesises
  //  to sixteen 5-bit adders in series: 10.8 ns of logic, which failed
  //  timing at -0.465 ns and was the whole of that failure. Four groups of
  //  four summed pairwise is three levels instead of sixteen.
  //
  //  Registering it costs a cycle of staleness in the count the admission
  //  test sees. That is harmless here: consecutive triggers come from SNES
  //  register writes, which are tens of clocks apart, so the count is never
  //  read in the cycle after it changed. It keeps the trigger path down to
  //  one register, one compare.
  function [2:0] pop4;
    input [3:0] b;
    pop4 = {2'd0, b[0]} + {2'd0, b[1]} + {2'd0, b[2]} + {2'd0, b[3]};
  endfunction
  wire [2:0] pg0 = pop4(f_play[3:0]);
  wire [2:0] pg1 = pop4(f_play[7:4]);
  wire [2:0] pg2 = pop4(f_play[11:8]);
  wire [2:0] pg3 = pop4(f_play[15:12]);
  wire [4:0] play_now = ({2'd0, pg0} + {2'd0, pg1}) + ({2'd0, pg2} + {2'd0, pg3});
  reg  [4:0] play_count = 5'd0;
  always @(posedge clk) play_count <= aud_rst ? 5'd0 : play_now;

  integer i, j;
  initial begin
    for (i = 0; i < N; i = i + 1) begin
      fp_ram[i] = 24'd0; fd_ram[i] = 24'd0; fg_ram[i] = 2'd0; fe_ram[i] = 24'd0;
      f_lead[i] = 3'd0;  st_flags[i] = 2'd0;
    end
    for (i = 0; i < 4; i = i + 1) fg_guard[i] = 24'd0;
    for (j = 0; j < N*4; j = j + 1) fs_ram[j] = {FS_W{1'b0}};
    fs_q = {FS_W{1'b0}};
  end

  // ---- the queues ----
  //  ch0, ch1: 1,024 samples each. ch2-15: 512 each. 9,216 words.
  localparam integer QWORDS = 9216;
  reg [15:0] q_ram [0:QWORDS-1];
  // Deliberately not initialised: Quartus refuses an elaboration loop this
  // long, and nothing reads a slot before the filler has written it -- the
  // fill position is what the read port checks against.

  function [13:0] qbase; input [CHW-1:0] ch;
    qbase = (ch < 2) ? {ch[0], 10'd0}                       // 0, 1024
                     : (14'd2048 + (({10'd0, ch} - 14'd2) << 9));
  endfunction
  function [13:0] qmask; input [CHW-1:0] ch;
    qmask = (ch < 2) ? 14'd1023 : 14'd511;
  endfunction

  // ---- the mixer ----
  wire        mx_cfg_we;
  wire [CHW-1:0] mx_cfg_ch;
  wire  [2:0] mx_cfg_field;
  wire [31:0] mx_cfg_data;
  wire        mx_rd_req;
  wire [CHW-1:0] mx_rd_ch;
  wire [31:0] mx_rd_addr;
  reg         mx_rd_ack;
  reg  signed [15:0] mx_rd_data;
  wire signed [31:0] mx_out_l, mx_out_r;
  wire        mx_out_valid, mx_busy;
  wire [23:0] mx_pos_out;
  reg  [CHW-1:0] mx_pos_sel;
  reg         mx_render;

  // config writes: every register byte that belongs to the mixer pushes its
  // whole field. cfg_field 2 (flags) carries active and the per-channel prime.
  reg        cfg_we_r;
  reg  [2:0] cfg_field_r;
  reg [31:0] cfg_data_r;
  reg [CHW-1:0] cfg_ch_r;
  assign mx_cfg_we    = cfg_we_r;
  assign mx_cfg_ch    = cfg_ch_r;
  assign mx_cfg_field = cfg_field_r;
  assign mx_cfg_data  = cfg_data_r;

  // The mixer's sequencer state and channel flags come out of reset, not out
  // of initial values, so it gets a power-on pulse of its own.
  reg [3:0] por = 4'hF;
  always @(posedge clk) if (por != 0) por <= por - 4'd1;
  wire mx_rst = (por != 0) | aud_rst;       // a reset silences every channel

  hx_mixer_bram #(.N(N), .CHW(CHW)) mixer (
    .clk(clk), .rst(mx_rst),
    .cfg_we(mx_cfg_we), .cfg_ch(mx_cfg_ch), .cfg_field(mx_cfg_field), .cfg_data(mx_cfg_data),
    .ch_mute({N{1'b0}}),
    .headroom_bits(r_headroom), .out_shift(4'd0), .out_offset(32'sd0),
    .out_min(-32'sd32768), .out_max(32'sd32767),
    .start(1'b0), .render(mx_render),
    .rd_req(mx_rd_req), .rd_ch(mx_rd_ch), .rd_addr(mx_rd_addr),
    .rd_ack(mx_rd_ack), .rd_data(mx_rd_data),
    .out_l(mx_out_l), .out_r(mx_out_r), .out_valid(mx_out_valid), .busy(mx_busy),
    .pos_sel(mx_pos_sel), .pos_out(mx_pos_out)
  );

  // ---- starting a voice ----
  //  A start cannot go straight to the mixer. The mixer primes a channel by
  //  fetching its first taps immediately, and at that moment the queue is
  //  still empty, so the voice would open on two samples of silence and two
  //  counted underruns. Instead a start sets the filler going, and the mixer
  //  is told to play only once that channel has a few samples queued -- about
  //  a microsecond later, and always inside the same frame.
  reg [N-1:0] pend_start = 0;              // triggered, waiting for samples
  reg [N-1:0] pend_stop  = 0;              // finished, waiting to be released
  reg        start_issued, stop_issued;
  reg [CHW-1:0] start_ch, stop_ch;

  reg [CHW-1:0] rdy_ch;
  reg        rdy_any;
  reg [CHW-1:0] fin_ch;
  reg        fin_any;
  integer    si;
  always @* begin                          // first channel with enough queued
    rdy_any = 1'b0;
    rdy_ch  = 0;
    for (si = N-1; si >= 0; si = si - 1)
      if (pend_start[si] && f_lead[si] >= 3'd4) begin
        rdy_any = 1'b1;
        rdy_ch  = si[CHW-1:0];
      end
  end
  always @* begin                          // first channel waiting to be let go
    fin_any = 1'b0;
    fin_ch  = 0;
    for (si = N-1; si >= 0; si = si - 1)
      if (pend_stop[si]) begin
        fin_any = 1'b1;
        fin_ch  = si[CHW-1:0];
      end
  end

  // ---- register writes ----
  reg [15:0] underruns = 0, accesses = 0, renders = 0;
  reg        trig_hit;                     // a start/stop landed this cycle
  reg [CHW-1:0] trig_ch;
  reg        trig_on;

  always @(posedge clk) begin
    cfg_we_r     <= 1'b0;
    trig_hit     <= 1'b0;
    start_issued <= 1'b0;
    stop_issued  <= 1'b0;

    // a voice whose queue has filled enough goes active, and primes
    if (rdy_any & ~chan_wr) begin
      cfg_we_r     <= 1'b1;
      cfg_ch_r     <= rdy_ch;
      cfg_field_r  <= 3'd2;
      //  bit0 cubic, bit1 active, bit2 muted, bit3 loop, bit4 prime
      cfg_data_r   <= {27'd0, 1'b1, 1'b0, st_flags[rdy_ch][1], 1'b1, st_flags[rdy_ch][0]};
      start_issued <= 1'b1;
      start_ch     <= rdy_ch;
    end else if (fin_any & ~chan_wr) begin
      // A voice that has played its last sample is let go here: the mixer
      // channel goes inactive, so it stops being visited, stops advancing a
      // source position past the end of its span for ever, and stops showing
      // up as playing. Nothing else would ever release it.
      cfg_we_r    <= 1'b1;
      cfg_ch_r    <= fin_ch;
      cfg_field_r <= 3'd2;
      cfg_data_r  <= 32'd0;
      stop_issued <= 1'b1;
      stop_ch     <= fin_ch;
    end

    if (soft_rst != 0) soft_rst <= soft_rst - 4'd1;
    // Each counter is zeroed in the block that increments it: a register
    // driven from two always blocks is a multiple-driver error in synthesis,
    // where simulation just picks a winner.
    if (aud_rst) r_ctrl <= 8'h00;          // takes the mixer off the DAC

    if (glob_wr) begin
      case (reg_a)
        4'h0: r_ctrl     <= din;
        4'h1: begin r_chsel <= din[CHW-1:0]; r_segsel <= din[5:4]; end
        4'h2: r_headroom <= din[3:0];
        4'h3: if (din[0]) soft_rst <= 4'hF;
        default: ;
      endcase
    end

    //  $3C57, read back from the same address. Out-of-range means "all of
    //  them", so a game that never sets it behaves exactly as before.
    if (diag_wr & (reg_a == 4'hA)) s_guard[7:0]  <= din;
    if (diag_wr & (reg_a == 4'hB)) s_guard[15:8] <= din;
    if (diag_wr & (reg_a == 4'hC) & (r_chsel < 4)) begin
      fg_guard[r_chsel[1:0]] <= {din, s_guard};
      guard_en[r_chsel[1:0]] <= 1'b1;
    end
    if (aud_rst) guard_en <= 4'd0;

    if (diag_wr & (reg_a == 4'h7))
      r_maxvoices <= (din == 8'd0 || din > 8'd16) ? 5'd16 : din[4:0];
    if (aud_rst) r_maxvoices <= 5'd16;

    if (chan_wr) begin
      case (reg_a)
        4'h0: f_src[7:0]    <= din;
        4'h1: f_src[15:8]   <= din;
        4'h2: f_src[23:16]  <= din;
        4'h3: f_len[7:0]    <= din;
        4'h4: f_len[15:8]   <= din;
        4'h5: f_len[23:16]  <= din;
        default: ;
      endcase
      // mixer fields: assemble, then push the whole field
      cfg_ch_r <= r_chsel;
      case (reg_a)
        4'h6: begin s_step_lo[7:0]   <= din;
                    cfg_field_r <= 3'd0; cfg_data_r <= {s_step_lo[31:8], din};       cfg_we_r <= 1'b1; end
        4'h7: begin s_step_lo[15:8]  <= din;
                    cfg_field_r <= 3'd0; cfg_data_r <= {s_step_lo[31:16], din, s_step_lo[7:0]}; cfg_we_r <= 1'b1; end
        4'h8: begin s_step_lo[23:16] <= din;
                    cfg_field_r <= 3'd0; cfg_data_r <= {s_step_lo[31:24], din, s_step_lo[15:0]}; cfg_we_r <= 1'b1; end
        4'h9: begin s_step_lo[31:24] <= din;
                    cfg_field_r <= 3'd0; cfg_data_r <= {din, s_step_lo[23:0]};       cfg_we_r <= 1'b1; end
        4'hA: begin s_step_hi <= din;
                    cfg_field_r <= 3'd1; cfg_data_r <= {24'd0, din};                 cfg_we_r <= 1'b1; end
        4'hB: begin s_vol  <= din;
                    cfg_field_r <= 3'd3; cfg_data_r <= q15(din);                     cfg_we_r <= 1'b1; end
        4'hC: begin s_panl <= din;
                    cfg_field_r <= 3'd4; cfg_data_r <= q15(din);                     cfg_we_r <= 1'b1; end
        4'hD: begin s_panr <= din;
                    cfg_field_r <= 3'd5; cfg_data_r <= q15(din);                     cfg_we_r <= 1'b1; end
        4'hE: begin s_flags <= din; end     // taken up by the trigger below
        4'hF: begin
                // Start: hand the span to the filler and rewind it. The mixer
                // hears about it once the queue has samples (above). Stop: the
                // mixer goes inactive at once, and the filler with it.
                //  bit 1 commits this segment without touching playback,
                //  which is how segments 1..3 of a chain get written. With
                //  bit 1 clear and the segment select at its default of 0,
                //  this is exactly what T8 did.
                trig_hit <= ~din[1];
                trig_ch  <= r_chsel;
                trig_on  <= din[0];
                fs_ram[{r_chsel, r_segsel}] <=
                    {{s_flags[7], s_flags[6], s_flags[5], s_flags[4]},
                     f_len, f_src};
                st_flags[r_chsel] <= s_flags[1:0];
                if (!din[0]) begin
                  cfg_field_r <= 3'd2;
                  cfg_data_r  <= 32'd0;     // inactive, not primed
                  cfg_we_r    <= 1'b1;
                end
              end
        default: ;
      endcase
    end
  end

  // ---- reads ----
  always @* begin
    dout = 8'h00;
    if (chan_hit) begin
      case (reg_a)
        4'h0: dout = f_src[7:0];    4'h1: dout = f_src[15:8];   4'h2: dout = f_src[23:16];
        4'h3: dout = f_len[7:0];    4'h4: dout = f_len[15:8];   4'h5: dout = f_len[23:16];
        4'h6: dout = s_step_lo[7:0];    4'h7: dout = s_step_lo[15:8];
        4'h8: dout = s_step_lo[23:16];  4'h9: dout = s_step_lo[31:24];
        4'hA: dout = s_step_hi;     4'hB: dout = s_vol;
        4'hC: dout = s_panl;        4'hD: dout = s_panr;
        4'hE: dout = s_flags;       4'hF: dout = {7'd0, f_play[r_chsel]};
        default: ;
      endcase
    end else if (strm_hit) begin
      case (reg_a)
        4'h0: dout = r_rdpos[7:0];
        4'h1: dout = r_rdpos[15:8];
        4'h2: dout = r_rdpos[23:16];
        4'h3: dout = {7'd0, rdpos_valid};
        default: ;
      endcase
    end else if (diag_hit) begin
      case (reg_a)
        4'h0: dout = requests[7:0];    4'h1: dout = requests[15:8];
        4'h2: dout = d_pos[7:0];       4'h3: dout = d_pos[15:8];
        4'h4: dout = d_drain[7:0];     4'h5: dout = d_drain[15:8];
        4'h6: dout = d_state;          4'h7: dout = {3'd0, r_maxvoices};
        4'h8: dout = yield_us[7:0];    4'h9: dout = yield_us[15:8];
        //  $3C5A/$3C5B, which the retired underrun guard used to own.
        4'hA: dout = clamps[7:0];      4'hB: dout = clamps[15:8];
        4'hE: dout = drops[7:0];       4'hF: dout = drops[15:8];
        default: ;
      endcase
    end else if (glob_hit) begin
      case (reg_a)
        4'h0: dout = r_ctrl;
        4'h1: dout = {{(8-CHW){1'b0}}, r_chsel};
        4'h2: dout = {4'd0, r_headroom};
        4'h3: dout = {7'd0, (soft_rst != 0)};
        4'h4: dout = underruns[7:0];   4'h5: dout = underruns[15:8];
        4'h6: dout = accesses[7:0];    4'h7: dout = accesses[15:8];
        4'h8: dout = f_play[7:0];      4'h9: dout = f_play[15:8];
        4'hA: dout = mix_l[7:0];       4'hB: dout = mix_l[15:8];
        4'hC: dout = mix_r[7:0];       4'hD: dout = mix_r[15:8];
        4'hE: dout = renders[7:0];     4'hF: dout = renders[15:8];
        default: ;
      endcase
    end
  end

  // ---- what the filler is thinking (bring-up) ----
  //  The filler stops fetching for one of two reasons: the span is done, or
  //  it believes the queue is full. Those are the two subtractions below, so
  //  when the cart says "it fetched a few hundred samples and then stopped",
  //  these say which of them it decided and on what numbers.
  always @(posedge clk) begin
    if (yield) begin
      us_div <= (us_div == 7'd95) ? 7'd0 : us_div + 7'd1;
      if (us_div == 7'd95) yield_us <= yield_us + 16'd1;
    end
  end

  // ---- the mixer's read port: a queue lookup, two cycles ----
  //  Stage 1 latches the request and starts both RAM reads; stage 2 compares
  //  the fill position and answers. Asking for a sample the filler has not
  //  produced is an underrun: it answers silence and counts it, because the
  //  mixer cannot be made to wait -- it has a sample period to finish in.
  reg        rd_s1 = 1'b0, rd_s2 = 1'b0;
  reg [23:0] rd_idx_s1;
  reg [CHW-1:0] rd_ch_s1;
  reg [15:0] q_dout;
  reg [23:0] fp_dout;

  always @(posedge clk) begin
    mx_rd_ack <= 1'b0;
    rd_s2     <= rd_s1;
    rd_s1     <= 1'b0;

    if (mx_rd_req & ~rd_s1 & ~rd_s2 & ~mx_rd_ack) begin
      rd_s1     <= 1'b1;
      rd_idx_s1 <= mx_rd_addr[23:0];
      rd_ch_s1  <= mx_rd_ch;
      q_dout    <= q_ram[qbase(mx_rd_ch) + (mx_rd_addr[13:0] & qmask(mx_rd_ch))];
      fp_dout   <= fp_ram[mx_rd_ch];
    end

    if (aud_rst) underruns <= 16'd0;

    if (rd_s2) begin
      if (rd_idx_s1 < fp_dout) begin
        mx_rd_data <= q_dout;
      end else begin
        // Past the end of a span that is fully queued is just the end of the
        // sound. An underrun is the other case: the filler owes samples and
        // has not delivered them, which is the number the cart test watches.
        mx_rd_data <= 16'sd0;
        if (f_play[rd_ch_s1] & ~f_done[rd_ch_s1]) underruns <= underruns + 16'd1;
      end
      mx_rd_ack <= 1'b1;
    end
  end

  // ---- the filler ----
  //  Round-robin over the channels. A visit reads the channel's drain
  //  position, then fetches up to BURST samples while the queue has room and
  //  the span has samples left. Bursting is what makes the refill window
  //  affordable: the per-visit overhead is paid once per 32 samples.
  localparam F_IDLE = 3'd0, F_POS = 3'd1, F_CHK = 3'd2, F_SYNC = 3'd3,
             F_DEC  = 3'd4, F_REQ = 3'd5, F_WR   = 3'd6, F_NEXT = 3'd7;

  reg  [2:0] fst = F_IDLE;
  reg  [CHW-1:0] fch = 0;
  //  Two counters, not one. f_pos counts samples QUEUED since the voice
  //  started and is the only thing the mixer's drain may be compared with.
  //  f_off is the offset INSIDE the current segment and is the only thing an
  //  address may be formed from. With one segment they are equal and the
  //  distinction is invisible; with a chain, f_off returns to zero at a seam
  //  while f_pos carries on, because the mixer is still draining samples
  //  queued before the seam and knows nothing about it. See docs/mixer.md.
  reg [23:0] f_pos, f_off, f_drain;

  //  The segment RAM's registered output, sliced back into the three fields
  //  it holds. These were three separate output registers before the merge;
  //  a slice of a register is still a register, so every consumer sees the
  //  same thing one cycle after the address, and psram_addr below stays
  //  combinational off a registered value exactly as it was.
  wire [23:0] f_cur_src = fs_q[23:0];
  wire [23:0] f_cur_len = fs_q[47:24];
  wire  [3:0] f_cur_flg = fs_q[51:48];    // ring, more, loop, bram
  reg [23:0] f_end;                         // queue position where the source ran out
  //  Where this segment WILL run out, worked out a state early. The filler
  //  writes queue slot f_pos for source offset f_off, so (f_pos - f_off) is
  //  the mapping between the two and it survives both a burst and a
  //  catch-up, which move the pair together. Computing it here rather than
  //  where the end is latched keeps a 24-bit subtract off the path from the
  //  segment-flags RAM to the end RAM -- one cycle of RAM-out, arithmetic
  //  and RAM-in, which missed 96 MHz by 0.574 ns. The same shape is why
  //  F_SYNC exists at all.
  reg [23:0] f_endcand;

  //  Everything that acts on the segment flags writes another RAM: the end
  //  position, the segment index, the done bit. Straight from the flags RAM
  //  that is RAM-out, decode, RAM-in in one cycle, which missed 96 MHz
  //  twice over. A registered copy taken a state before they are used
  //  breaks it into two ordinary paths -- the same remedy that put F_SYNC
  //  between the drain read and the compare.
  //  A second copy of the segment length, one state later. f_cur_len is
  //  nominally a register, but it is the destination of an M9K read and
  //  Quartus packs it into the RAM's own output register -- so every
  //  comparison against it starts at the RAM's address register and has to
  //  cross the array in the same cycle it decides a write. Copying it into
  //  ordinary logic once gives the comparisons a plain register to start
  //  from. The same is not needed for f_cur_src: that one feeds the PSRAM
  //  address pins, not a register array.
  reg [23:0] f_len_q;
  //  A ring's size is a power of two, so wrapping is a mask rather than a
  //  comparison. That is not just cheaper: it lets f_off keep counting
  //  ABSOLUTE samples read from the ring instead of being rewound every
  //  lap. The underrun guard needs exactly that count, because what it
  //  compares against is how many samples the ARM has written -- a number
  //  that also only goes up. Rewinding the offset each lap threw the
  //  information away and left nothing to compare.
  reg [23:0] f_ringmask;
  reg [23:0] f_guard;                       // this channel's guard, held for the visit
  reg [23:0] f_del;                         // fd_ram[fch], held for this visit
  reg  [1:0] f_seg;                         // this channel's segment, registered
  reg  [3:0] f_flg_q;
  wire       f_ring = f_flg_q[0];
  wire       f_more = f_flg_q[1];
  wire       f_loop = f_flg_q[2];
  //  A stream lane rather than PSRAM. For such a segment `src` carries the
  //  LANE NUMBER in its low two bits instead of an address -- there is no
  //  address to carry, because the lane is the address.
  wire       f_bram = f_flg_q[3];
  //  A registered copy of the lane, taken in F_SYNC beside f_flg_q. NOT
  //  f_cur_src[0] directly: that is a slice of the segment RAM's output, and
  //  using it to select f_wrpos put the RAM read into f_src_left, then
  //  f_hungry, then the next-state decision -- which missed 96 MHz by
  //  0.494 ns. The same shape that has failed here three times before, and
  //  the same remedy each time: a register one state earlier, so the
  //  comparison starts from a plain flop. f_len_q exists for exactly this.
  reg        f_lane_q = 1'b0;
  reg [13:0] f_base, f_mask;
  reg  [5:0] f_burst;
  reg        f_abort;                       // a trigger landed on this channel

  // Samples already queued. While a start is pending the drain pointer is
  // still the previous sound's -- the mixer has not primed the channel yet --
  // and it is ahead of the rewound fill position, so the subtraction
  // underflows and the channel reads as full for ever. A voice would then
  // play once and never again. Until it primes, what is queued is simply
  // what has been fetched.
  wire [23:0] f_room  = pend_start[fch] ? f_pos : (f_pos - f_drain);
  wire [23:0] f_depth = {10'd0, f_mask} + 24'd1;
  //  Room is a queue question, so it uses f_pos. Whether there is anything
  //  left to fetch is a source question, so it uses f_off.
  //  A linear segment runs out of source at its length. A ring never does:
  //  what bounds it is how far the ARM has filled, which is the underrun
  //  guard, and until that exists a ring is simply always willing.
  //  A distance, not a comparison. Both counters wrap at 24 bits, so a
  //  plain "<" reads backwards the moment the writer wraps and the reader
  //  has not. The difference taken as a signed quantity is how far ahead
  //  the writer is, and only a positive distance means there is anything
  //  there to read.
  wire [23:0] f_gdist  = f_guard - f_off;
  wire        f_gahead = (f_gdist != 24'd0) & ~f_gdist[23];
  wire        f_guarded = (fch < 4) & guard_en[fch[1:0]];

  wire [23:0] f_wrpos = f_lane_q ? str_wrpos1 : str_wrpos0;

  //  The same distance test the guard uses, and for the same reason: both
  //  counters wrap at 24 bits, so a plain "<" reads backwards the moment
  //  the writer wraps and the reader has not. What changed is where the
  //  number comes from -- the hardware write pointer in its own clock
  //  domain, rather than a value the ARM published through the 65816.
  //  There is nothing left to tear, lag, or come up uninitialised.
  wire [23:0] f_wdist  = f_wrpos - f_off;
  wire        f_wahead = (f_wdist != 24'd0) & ~f_wdist[23];

  //  A BRAM lane is bounded by the hardware write pointer, always -- there
  //  is no unguarded case for it, because the pointer exists whether or not
  //  anyone armed anything. That is the whole gain over the guard: a lane
  //  with nothing written reads as empty rather than as willing.
  wire        f_src_left = f_bram ? f_wahead
                         : f_ring ? (~f_guarded | f_gahead)
                         : f_loop ? 1'b1
                                  : (f_off < f_len_q);
  wire        f_hungry = f_play[fch] & f_src_left & (f_room < f_depth);

  //  A BRAM segment never asks PSRAM for anything, so the arbiter never
  //  sees it and the 65816 is never held up by it.
  assign psram_req   = (fst == F_REQ) & yield & ~f_bram;
  assign psram_we    = 1'b0;
  //  A ring reads at its offset modulo the ring size; a linear segment
  //  reads straight through. f_off counts absolute samples either way.
  wire [23:0] f_rdoff = f_ring ? (f_off & f_ringmask) : f_off;
  assign psram_addr  = f_cur_src + {f_rdoff[22:0], 1'b0};
  assign psram_wdata = 16'd0;

  //  The lane is the segment's src, and the offset is the same f_rdoff the
  //  PSRAM path uses -- a lane is a ring of 1,024 samples, so the ring mask
  //  does the wrapping and this is just its low bits.
  assign str_lane = f_lane_q;
  assign str_off  = f_rdoff[9:0];

  //  A block RAM read answers in a cycle, so it needs a handshake rather
  //  than an arbiter. One wait state: the address is presented in the first
  //  cycle of F_REQ and hx_stream_buf registers its output, so the sample
  //  is valid in the second. Deliberately not optimised to one cycle --
  //  three cycles a sample is 32M samples a second at 96 MHz against the
  //  176,400 four full-rate lanes need, so the headroom is 180x and the
  //  simpler handshake is worth more than the cycle.
  //  Defined from the start, not left to a reset: an output reg that comes
  //  up X has already cost this project four debugging sessions, the most
  //  recent being wr_pos in hx_stream_buf two commits ago.
  initial begin
    str_rdpos0 = 24'd0;
    str_rdpos1 = 24'd0;
  end

  reg bram_wait = 1'b0;
  always @(posedge clk)
    bram_wait <= (fst == F_REQ) & f_bram & ~bram_wait;

  //  One pair of names for both sources, so the fetch state below does not
  //  have to know which one it is reading.
  wire        fetch_ack  = f_bram ? bram_wait  : psram_ack;
  wire [15:0] fetch_data = f_bram ? str_data   : psram_rdata;

  always @(posedge clk) begin
    case (fst)
      F_IDLE: begin
        f_abort    <= 1'b0;
        mx_pos_sel <= fch;
        //  Only the segment index here. Addressing the segment RAMs with
        //  {fch, fg_ram[fch]} put a sixteen-way mux in front of a RAM
        //  address and then the array read behind it, so one cycle had to
        //  carry two dependent memory lookups. That is what actually missed
        //  96 MHz; the arithmetic downstream was a symptom. F_POS was a
        //  do-nothing spacer, so the second lookup costs no extra cycle.
        f_seg      <= fg_ram[fch];
        f_end      <= fe_ram[fch];
        f_base     <= qbase(fch);
        f_mask     <= qmask(fch);
        f_pos      <= fp_ram[fch];
        f_del      <= fd_ram[fch];
        //  An idle channel never reaches F_POS -- the filler skips it in one
        //  cycle -- so without this the readout would keep whatever that
        //  channel held when it last played, and the ARM would size a refill
        //  for a stream that had stopped.
        if ((fch == r_chsel) & ~f_play[fch]) begin
          r_rdpos     <= 24'd0;
          rdpos_valid <= 1'b1;
        end
        f_guard    <= fg_guard[fch[1:0]];
        f_burst    <= 6'd32;
        // A channel with nothing playing costs one cycle, not the five a
        // full visit takes. With one voice sounding out of sixteen that is
        // most of the round, and the round happens between every burst.
        if (yield) fst <= f_play[fch] ? F_POS : F_NEXT;
      end

      // pos_sel reaches the mixer during F_POS and pos_out lands the cycle
      // after that, so the drain pointer can only be latched in F_CHK
      F_POS: begin
        f_off      <= f_pos - f_del;
        //  Free: the same subtraction this state already does.
        if (fch == r_chsel) begin
          r_rdpos     <= f_pos - f_del;
          rdpos_valid <= 1'b1;
        end
        fs_q       <= fs_ram[{fch, f_seg}];
        fst <= F_CHK;
      end

      //  The drain pointer only ever goes from the mixer's RAM into this
      //  register here. Comparing it and writing the result back into the
      //  fill-position RAM in the same cycle was a RAM-out to RAM-in path
      //  that missed 96 MHz by 0.09 ns, so the compare waits for F_SYNC.
      F_CHK: begin
        f_len_q <= f_cur_len;
        f_drain <= mx_pos_out;
        fst     <= F_SYNC;
      end

      //  If the mixer has run past what the filler produced -- a refill
      //  window that closed for too long -- the channel would otherwise sit
      //  at a fill position behind the drain for ever, since the queued
      //  count is unsigned and reads as enormous. Skip forward to where the
      //  mixer is and carry on: a stream drops the samples it missed rather
      //  than falling permanently silent. Not while a start is pending: the
      //  drain pointer is still the previous sound's until the voice primes.
      F_SYNC: begin
        f_endcand  <= f_pos - f_off + f_len_q;
        f_ringmask <= f_len_q - 24'd1;
        f_flg_q   <= f_cur_flg;
        f_lane_q  <= f_cur_src[0];
        //  Only once the mixer is known to be inside THIS span. Between a
        //  start being issued and the mixer priming, the drain pointer still
        //  reads the previous sound's position -- past the end -- and this
        //  would "catch up" by skipping the fill position there, so
        //  everything after the first few samples came out of stale ring
        //  contents. On the cart that was the fifteenth press: fourteen
        //  channels, so the fifteenth is the first reuse of one, and it
        //  played garbage.
        //  Correct for a PSRAM source and fatal for a BRAM lane, which is
        //  why F_DEC below has to undo part of it. A file has data at any
        //  offset, so skipping forward drops the audio that was missed and
        //  carries on. A lane only has what the ARM has written, so skipping
        //  f_off to the mixer's position puts the read head AT or PAST the
        //  write pointer: f_wahead goes false and the filler never fetches
        //  again. Meanwhile str_rdpos still holds the last FETCHED offset,
        //  so the ARM computes lane_wr - rdpos, sees a full lane and stops
        //  writing. Both sides are individually right and jointly stuck, and
        //  one starve is enough to make it permanent -- which is the whole
        //  of the "plays once and goes quiet" on the cart.
        if (f_started[fch] && f_drain > f_pos) begin
          f_pos       <= f_drain;
          fp_ram[fch] <= f_drain;
          f_off       <= f_drain - f_del;   // the difference did not move
        end
        fst <= F_DEC;
      end

      F_DEC: begin
        //  A lane's read head may not pass its write pointer, and the ARM
        //  must be told wherever it moves.
        //
        //  Here and not in F_SYNC with the catch-up itself: f_lane_q is
        //  ASSIGNED in F_SYNC, so f_wrpos there still selects the previous
        //  channel's lane. Taking the lane from f_cur_src[0] instead would
        //  put a segment-RAM output into a one-cycle decision, which is the
        //  shape that has cost this core four timing fixes. By F_DEC
        //  f_lane_q, f_flg_q and the caught-up f_off are all flops.
        //
        //  Run every visit rather than only after a catch-up. f_off equal to
        //  the write pointer is the ordinary "nothing new" state and the
        //  clamp is a no-op there, while publishing f_off unconditionally is
        //  what keeps the ARM's room calculation from going stale at all --
        //  the staleness, not just the overshoot, is half of the deadlock.
        if (f_play[fch] & f_bram) begin
          if (~f_wahead) begin
            f_off       <= f_wrpos;        // back to the newest written sample
            f_del       <= f_pos - f_wrpos;
            fd_ram[fch] <= f_pos - f_wrpos;
            //  Only when it actually moves the head. f_off already equal to
            //  the write pointer is the ordinary "nothing new" state and
            //  discards nothing, so counting that would bury the signal.
            if (f_off != f_wrpos) clamps <= clamps + 16'd1;
          end
          if (f_lane_q) str_rdpos1 <= f_wahead ? f_off : f_wrpos;
          else          str_rdpos0 <= f_wahead ? f_off : f_wrpos;
        end
        //  Finished is a position, not an event. It used to be set only when
        //  a sample was actually fetched at the end of the span -- but a
        //  starved channel gets skipped forward by the catch-up above,
        //  possibly straight past the end, and then nothing is ever fetched
        //  there and the span is never marked done. The voice then never
        //  releases, so it keeps being mixed for ever and the next voice
        //  starves worse: at sixteen on the cart, none of them released.
        //  Latch once, and back off the overshoot. The catch-up drags both
        //  counters forward together, so a starved channel arrives here with
        //  f_off PAST the end of its span -- 93 on an 80-sample span, in the
        //  case that found this. The queue position where the source really
        //  ran out is that far back from f_pos. Latching f_pos raw puts the
        //  release point beyond anything the mixer will ever reach, and the
        //  voice never releases.
        //  The ~f_ring term here is belt and braces and is NOT covered by a
        //  directed test. In normal running the wrap keeps a ring's offset
        //  below its length so this never fires for one, and after a starve
        //  the catch-up lands the offset back inside the ring before this
        //  state sees it -- measured at off=35 of len=40. It stays because
        //  the window where a starved ring's offset exceeds its length is
        //  transient rather than impossible, and a ring marked finished is
        //  a music track that stops on a lag frame. The reachable half of
        //  the same behaviour, the wrap itself, is covered.
        if (f_play[fch] & ~f_done[fch] & ~f_ring & ~f_loop & ~f_more
                        & (f_off >= f_len_q)) begin
          f_done[fch] <= 1'b1;
          fe_ram[fch] <= f_endcand;
        end

        //  A channel is only "inside its span" once the mixer's own position
        //  is within it. Until then the drain pointer still reads the
        //  PREVIOUS sound's, which is past the end -- so a short span that
        //  the filler finishes before the mixer has primed would look
        //  finished and be released before it ever sounded. Retriggering a
        //  voice did exactly that.
        //  Against f_pos, not the segment length: with a chain the drain
        //  counts the whole voice while a length is only one segment's.
        //  For a single segment the two are the same test.
        if (f_play[fch] & ~pend_start[fch] & (f_drain < f_pos))
          f_started[fch] <= 1'b1;

        // Finished: the whole span is queued and the mixer has played out to
        // its end. Ask for the channel to be released.
        //  The drain pointer runs ahead of what has been heard: the mixer
        //  fetches into its interpolation taps before it plays them, up to
        //  four of them for a cubic voice. Releasing the moment the pointer
        //  reaches the end would cut the last samples off.
        if (f_play[fch] & f_started[fch] & f_done[fch]
                        & (f_drain >= f_end + 24'd4)) begin
          f_play[fch]    <= 1'b0;
          pend_stop[fch] <= 1'b1;
        end
        if (f_play[fch]) begin             // snapshot a playing channel's view
          d_pos   <= f_pos[15:0];
          d_drain <= f_drain[15:0];
          //  Bit 3 was a hardwired spare. pend_start is the one bit that
          //  separates the two remaining stories, and f_room is why: it is
          //  pend_start ? f_pos : (f_pos - f_drain), so a pend_start that
          //  never clears makes f_room the raw fill position, which climbs
          //  past f_depth and reads as a permanently full queue. That stops
          //  the filler for good and is what the comment above f_room
          //  predicts in words -- "a voice would then play once and never
          //  again". Clear, and f_room really is the difference, so a full
          //  lane with POS == DRN cannot both be true and the fault is on
          //  the ARM's side of the seam instead.
          d_state <= {fch, pend_start[fch], f_hungry, f_done[fch], yield};
        end
        if (f_hungry & yield & ~f_abort) requests <= requests + 16'd1;
        fst <= (f_hungry & yield & ~f_abort) ? F_REQ : F_NEXT;
      end

      F_REQ: if (fetch_ack) begin
               q_ram[f_base + (f_pos[13:0] & f_mask)] <= fetch_data;
               fp_ram[fch] <= f_pos + 24'd1;
               f_pos       <= f_pos + 24'd1;
               f_off       <= f_off + 24'd1;
               //  Published where the sample actually lands, so it can
               //  never claim to have consumed something it has not. The
               //  ARM reads this over SPI; nothing relays it, which is the
               //  whole reason the old mailbox is going away.
               if (f_bram) begin
                 if (f_lane_q) str_rdpos1 <= f_off + 24'd1;
                 else          str_rdpos0 <= f_off + 24'd1;
               end
               accesses    <= accesses + 16'd1;
               f_burst     <= f_burst - 6'd1;
               if (f_lead[fch] != 3'd7) f_lead[fch] <= f_lead[fch] + 3'd1;
               //  The seam. A ring never ends: the offset wraps and the
               //  voice plays on until the game stops it. A linear segment
               //  with more behind it hands over to the next one, and the
               //  burst ends there so the reload happens through the normal
               //  F_IDLE path rather than duplicating it in the hot loop --
               //  a seam happens once per segment, not once per sample, so
               //  the extra visit costs nothing. Only the last segment of a
               //  chain marks the voice finished.
               if (~f_ring & (f_off + 24'd1 >= f_len_q)) begin
                 if (f_loop) begin
                   //  Back to the top of the body, sample-exact: the next
                   //  fetch is its first sample, with nothing skipped and
                   //  nothing repeated. Same rewind a seam does, which is
                   //  why an intro handing over to a loop is seamless.
                   f_off       <= 24'd0;
                   f_del       <= f_pos + 24'd1;
                   fd_ram[fch] <= f_pos + 24'd1;
                 end else if (f_more) begin
                   f_off       <= 24'd0;
                   f_del       <= f_pos + 24'd1;
                   fd_ram[fch] <= f_pos + 24'd1;
                   fg_ram[fch] <= fg_ram[fch] + 2'd1;
                   f_burst     <= 6'd0;          // end the burst at the seam
                 end else begin
                   f_done[fch] <= 1'b1;
                   fe_ram[fch] <= f_endcand;
                 end
               end
               fst         <= F_WR;
             end else if (~yield & ~f_bram) begin
               fst <= F_NEXT;            // the window closed mid-access
             end

      F_WR:  fst <= (f_burst != 0 && f_hungry && yield && !f_abort) ? F_REQ : F_NEXT;

      F_NEXT: begin
        fch <= fch + 1'b1;
        fst <= F_IDLE;
      end

      default: fst <= F_IDLE;
    endcase

    // A start or stop rewinds the channel. This sits after the state machine
    // so its write to fp_ram wins over a burst's: if the burst is inside the
    // channel being triggered its working copy is stale, and f_abort ends it
    // before it can put that stale position back.
    if (aud_rst) begin
      f_play     <= {N{1'b0}};
      pend_start <= {N{1'b0}};
      pend_stop  <= {N{1'b0}};
      f_done     <= {N{1'b0}};
      f_started  <= {N{1'b0}};
      accesses   <= 16'd0;
      requests   <= 16'd0;
    end

    if (start_issued) pend_start[start_ch] <= 1'b0;
    if (stop_issued)  pend_stop[stop_ch]   <= 1'b0;

    //  A start past the cap is refused outright rather than allowed to
    //  starve the ones already sounding. Retriggering a channel that is
    //  already playing is not a new voice, so it is always allowed.
    if (trig_hit & trig_on & ~f_play[trig_ch] & (play_count >= r_maxvoices)) begin
      drops <= drops + 16'd1;
    end else if (trig_hit) begin
      f_play[trig_ch]     <= trig_on;
      pend_start[trig_ch] <= trig_on;
      pend_stop[trig_ch]  <= 1'b0;
      f_started[trig_ch]  <= 1'b0;
      f_done[trig_ch]     <= 1'b0;
      fp_ram[trig_ch]     <= 24'd0;
      fd_ram[trig_ch]     <= 24'd0;
      fg_ram[trig_ch]     <= 2'd0;
      fe_ram[trig_ch]     <= 24'd0;
      f_lead[trig_ch]     <= 3'd0;
      if (trig_ch == fch) f_abort <= 1'b1;
    end

    //  Last, so a select always wins over a latch landing in the same cycle.
    if (glob_wr & (reg_a == 4'h1)) rdpos_valid <= 1'b0;

    if (aud_rst) drops <= 16'd0;    // last, so a reset always wins
  end

  // ---- render one mixer frame per DAC sample tick ----
  always @(posedge clk) begin
    mx_render <= 1'b0;
    if (aud_rst) renders <= 16'd0;
    else if (sample_req & ~mx_busy) begin
      mx_render <= 1'b1;
      renders   <= renders + 16'd1;
    end
    if (mx_out_valid) begin
      mix_l <= mx_out_l[15:0];
      mix_r <= mx_out_r[15:0];
    end
  end

endmodule
