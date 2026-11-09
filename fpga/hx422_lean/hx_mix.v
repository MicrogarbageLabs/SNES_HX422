`timescale 1 ns / 1 ns
// ============================================================
//  hx_mix.v -- the lean-audio serial mixer (G2): 16 voices, ONE 18x18
//  multiplier, voice state in one RAM, samples read straight from the
//  second bus. Bit-exact to ref/mix_ref.c, which is the specification.
//
//  LE budget is the point of this design, so:
//    - interpolation is four multiply-accumulates against a Catmull-Rom
//      weight table (256 phases, one block RAM, symmetric: it stores two of
//      the four weights and reads its mirror), not coefficient arithmetic;
//    - the weights go straight from the table's output register into the
//      multiplier: nothing holds them;
//    - gains and the master volume are three more multiplies through the
//      same multiplier; the master volume ramps, which is also the fade the
//      DAC stage used to need two multipliers for;
//    - results return through a 2-deep tag pipeline that says where each
//      product goes, so no state waits on the multiplier's latency;
//    - adders that only ever see one pair of inputs stay dedicated: an
//      adder costs about what a 2:1 mux in front of a shared one would.
//
//  Registers, $3C90-$3C9F:
//    +0     R/W voice word address: {voice[3:0], word[3:0]}
//    +1..3  W data bytes 0..2; +4 W byte 3, which writes the word and steps
//           the address. R +1..4 read the word at the address (with
//           BRINGUP = 0, rev 0.56's default, they read 0: only test ROMs
//           read voice words back).
//    +5/+6  W keyon mask, low then high (the high write applies it, at the
//           next pass, so a stereo pair starts in the same frame);
//           R the active mask
//    +7/+8  W keyoff mask, the same way. Keyon wins over keyoff.
//    +9     R/W bit 0 enable (the DAC stage starts on it); R bit 1 mid-pass
//    +A/+B  R/W master target, 9 bits (low, then bit 8); 256 = unity
//    +C     R passes that overran their frame (saturating)
//    +D/+E  R clocks the last pass took (of 2,048)
//    +F     R passes completed (wraps): proof the mixer is running
//    (+D..F are audio-timing instruments: with BRINGUP = 0, rev 0.54's
//    default, they read 0. +C, the overruns, stays: hx_mixer_overruns().)
//
//  Voice words: see mix_ref.c. W0 base | 16-bit<<24 | stereo<<25 | loop<<26
//  | stream<<27 | lane<<28 | IMA ADPCM<<29 (rev 0.30, mono; W5[12:0] its
//  block align, W13-W15 its decoder state, W12 the state at the loop
//  start). 8-bit samples are UNSIGNED, as WAV stores them (rev 0.30).
//  W1 length (a stream's head length), W2 loop
//  start, W3 step 4.16, W4 gains, W5 ring base, W6 ring size in frames,
//  any size (streams; rev 0.29, it was log2 of a power of two in W5); W8-11
//  and W12 its state (W8 bit 16: past the head; W12 the ring position).
//  A looping voice's W6 (rev 0.44): loop end [18:0] (0 = the length) and
//  repeats [31:24] (0 = until stopped; n = n more times, then on to the
//  length and the end); W8 [31:24] the repeats left, W6's at keyon.
//
//  Stream lanes (G3), $3CA0-$3CAF, lane 0 at +0, lane 1 at +8:
//    +0/+1  W the write index's low bytes, latched; +2 W bits 19:16, which
//           publishes it. R +0..2 the write index. (Both with BRINGUP only,
//           rev 0.56: games have the ARM publish, below; without it the
//           writes are ignored and +0..2 read 0.)
//    +3..5  R the read index (where the lane's voice has got to)
//    +6     R underruns (saturating): fetches the guard refused
//  The ARM publishes the same write index over SPI (mcu_wr_*), and reads
//  the read index back (rd0/rd1).
//
//  Handles (rev 0.41; resident sounds only from rev 0.43), $3C60-$3C6F: 256
//  sound records (eight words each, in 8 M9K; words 6-7 reserved) the 65816
//  writes once; a play is one write of the handle's number. A small machine
//  reads the record, takes the lowest free voice of 3-15 ("free" = not
//  active and not keyed on yet), works out the gains from the volume and pan
//  (the record's defaults, or the overrides written since the last play; the
//  balance law of hx_gains, on one 9 x 7 multiply), writes the voice's words
//  W0-W7 through port A (a 65816 write in the same clock wins, and the
//  machine waits), and keys the voice on: about 16 clocks. mix_ref.c has the
//  record layout and the registers. The active mask reads back with the
//  pending key-ons included, so the 65816's own voice search can't take one.
//  Rev 0.44: a record's loop (H0 bit 26, H4 {repeats, loop start}, H5 loop
//  end), and +4, stop by handle: every voice a play of that handle started,
//  and the 65816 hasn't keyed on since, is keyed off.
//  Rev 0.45: +5/+6, the pitch override, a 2.14 ratio on the record's step
//  (one 18 x 16 multiply, clamped under 4.0), used once like the others.
//  Rev 0.46: envelopes. A record's H6 (volume ADSR) and H7 (pitch sweep),
//  each by time or over the whole effect (repeats included). Voices have 32
//  words (the 65816 sees 0-15); a play writes W16-W22, and an envelope
//  voice's pass takes its step and gains from W21/W22. After each pass the
//  engine updates one group of four voices (each every 4 passes, 85 us):
//  the effect's progress (a 16-step divide), the ADSR, the release ramp,
//  the sweep through a 2^(i/256) table (hx_mix_exp.hex), one 20 x 20
//  multiplier. A stop of a voice with a volume envelope asks its release.
//  (Revs 0.40-0.42 also played sounds from PSRAM through a feeder; removed:
//  the sounds live in the cart SRAM, restored from PSRAM after an FMV.)
//
//  Effects (rev 0.49): an echo and a reverb, one each for the whole mix
//  (hx_fx.v, a microcoded engine that runs after the envelope group). W7 is a
//  voice's sends: [3:0] echo, [7:4] reverb. Four more products per voice, in
//  the store steps, sum them; a play writes W7 from H2[7:0], or from the send
//  override $3CE5 (used once, like the others). $3CE0-$3CE4 are the effects'
//  parameter page (hx_fx.v); the engine reads and writes its delay lines
//  through this module's second-bus port, which can write from this rev.
//
//  Steering (rev 0.50), $3CE8-$3CEF: a playing sound's volume, pan and pitch,
//  changed while it plays. +8 the handle, +9 pan, +A/+B volume, +C/+D a 2.14
//  ratio on the record's step (they stay), +F W a voice: if the voice's last
//  start was a play of that handle, the play machine reads the record again
//  and writes W3 (the pitch override's rule) and W4 (the gains) only, no
//  key-on; else nothing. R +F $00 made, $FF ignored. A steer written while a
//  play is under way waits for it. mix_ref.c has the rule; scene 11 tests it.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_mix #(
  parameter BRINGUP  = 1,                 // 0: no pass length or pass count readback (rev 0.54)
  // 1: the 3D core's mixer (docs/3d-core.md): the voices and the stream lanes only (music on
  // voices 0-1, voice lines on 2, written by the 65816), no control engine (handles, plays,
  // envelopes, steering, the pitch override) and no effects engine. $3C6x and $3CEx stay
  // claimed but do nothing and read 0. What's left is bit-exact to the full mixer.
  parameter LITE     = 0,
  parameter ROM_FILE = "hx_mix_rom.hex",
  parameter EXP_FILE = "hx_mix_exp.hex",
  parameter FX_FILE  = "hx_fx_ucode.hex",
  parameter CTL_FILE = "hx_mctl_ucode.hex"
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,
  output            reg_hit,
  output reg  [7:0] dout,

  // ---- frame clock from the DAC stage, and the result ----
  input             tick,
  output            mix_en,
  output reg signed [15:0] out_l = 16'sd0,
  output reg signed [15:0] out_r = 16'sd0,

  // ---- the second bus ----
  output            mx_req,
  output     [18:0] mx_addr,
  output            mx_we,         // rev 0.49: the effects write their delay lines
  output      [7:0] mx_wdata,
  input             mx_ack_in,     // rev 0.59: the records share the port (mx_ack below)
  input       [7:0] mx_rdata,

  // ---- stream lanes: the ARM's side (SPI) ----
  input             mcu_wr_we,
  input             mcu_wr_lane,
  input      [19:0] mcu_wr_val,
  output reg [19:0] rd0 = 20'd0,
  output reg [19:0] rd1 = 20'd0
);

  wire   pg_m    = (addr_q[15:4] == 12'h3C9);      // $3C9x: the mixer
  wire   pg_s    = (addr_q[15:4] == 12'h3CA);      // $3CAx: the stream lanes
  wire   pg_t    = (addr_q[15:4] == 12'h3C6);      // $3C6x: the handles (rev 0.41)
  wire   pg_f    = (addr_q[15:4] == 12'h3CE);      // $3CEx: the effects (rev 0.49)
  assign reg_hit = ~addr_q[22] & (pg_m | pg_s | pg_t | pg_f);
  wire   reg_wr  = wr_end & reg_hit & pg_m;
  wire   str_wr  = wr_end & reg_hit & pg_s;
  wire   tg_wr   = (LITE == 0) & wr_end & reg_hit & pg_t;
  wire   fx_wr   = (LITE == 0) & wr_end & reg_hit & pg_f;

  // the mixer's own fetches, and the effects' when they run (never both)
  reg        mr_req = 1'b0;
  reg [18:0] mr_addr = 19'd0;
  wire       fx_req, fx_we;
  wire [18:0] fx_addr;
  wire  [7:0] fx_wdata;
  wire       mf_req = mr_req | fx_req;
  // rev 0.59: the sound records' accesses (below) take the port between
  // them: ho, for one byte. The mixer and the effects see only their acks.
  reg        ho = 1'b0, ho_we = 1'b0;
  reg [31:0] hb = 32'd0;                 // the word to write, its next byte low
  reg [10:0] hb_a = 11'd0;               //   at {handle, word},
  reg  [1:0] hb_k = 2'd0;                //   that byte
  reg [10:0] hr_a = 11'd0;               // the word being read, and its byte
  reg  [1:0] hr_k = 2'd0;
  wire       mx_ack  = mx_ack_in & ~ho;
  assign mx_req   = mf_req | ho;
  assign mx_addr  = ho ? {6'b111111, ho_we ? {hb_a, hb_k} : {hr_a, hr_k}} : fx_req ? fx_addr : mr_addr;
  assign mx_we    = ho ? ho_we : (fx_req & fx_we);
  assign mx_wdata = ho ? hb[7:0] : fx_wdata;

  // ---- voice RAM: port A the 65816, port B the sequencer -------------------
  reg [31:0] vram [0:511];                // 32 words a voice (rev 0.46); the 65816 sees 0-15
  reg  [7:0] r_va = 8'd0;
  reg  [7:0] d0 = 8'd0, d1 = 8'd0, d2 = 8'd0;
  reg [31:0] qa, qb;
  wire       we_a = reg_wr & (addr_q[3:0] == 4'h4);
  reg  [8:0] ab;
  reg        we_b;
  reg [31:0] wd_b;
  integer i;
  initial for (i = 0; i < 512; i = i + 1) vram[i] = 32'd0;

  // port A: the 65816, and the handle machine when the 65816 isn't writing.
  // qa (what the 65816 reads back) only takes reads made at r_va.
  reg [15:0] tg_key = 16'd0;                // the play machine's key-on, one clock
  reg [15:0] tg_off = 16'd0;                // a stop by handle's key-off, one clock (rev 0.44)
  reg [15:0] envv = 16'd0, venv = 16'd0;   // envelope voices; with a volume envelope (rev 0.46)
  reg [15:0] relq = 16'd0;                 // their releases asked by a stop
  // the control engine's side (rev 0.53): port A, and its special registers
  wire       c_gnt;                       // its access, this clock
  wire       c_req, c_we, c_swe;
  wire [8:0] c_addr;
  wire [31:0] c_wd, c_swd;
  wire [4:0] c_sa;
  wire [3:0] c_sv;
  localparam W_POP = 5'd0, W_EDONE = 5'd1, W_KEYON = 5'd2, W_KEYOFF = 5'd3, W_ENV = 5'd4,
             W_RELSET = 5'd5, W_RELCLR = 5'd6, W_ACTCLR = 5'd7;
  wire [15:0] c_bit = 16'd1 << c_sv;
  wire        c_actclr = c_swe & (c_sa == W_ACTCLR);
  wire       c_wa = c_gnt & c_we;
  wire [8:0] pa_addr = c_gnt ? c_addr : {r_va[7:4], 1'b0, r_va[3:0]};
  reg [31:0] qa_raw;
  reg        qa_mine = 1'b1;
  // one address, one write enable, one datum: Quartus maps a port with two
  // write addresses to logic, not to the block RAM
  wire        pa_we = we_a | c_wa;
  wire [31:0] pa_wd = we_a ? {din, d2, d1, d0} : c_wd;
  always @(posedge clk) begin                       // port A
    if (pa_we) vram[pa_addr] <= pa_wd;
    qa_raw  <= vram[pa_addr];
    qa_mine <= ~c_gnt;
  end
  always @(posedge clk) if (qa_mine) qa <= qa_raw;
  always @(posedge clk) begin                       // port B
    if (we_b) vram[ab] <= wd_b;
    qb <= vram[ab];
  end

  // ---- weight table: {w1, w0}, q14 ----------------------------------------
  reg [31:0] rom [0:255];
  initial $readmemh(ROM_FILE, rom);
  reg  [7:0] ra;
  reg [31:0] rq;
  always @(posedge clk) rq <= rom[ra];

  // ---- control registers --------------------------------------------------
  reg        r_en = 1'b0;
  reg  [8:0] r_mtgt = 9'd256;
  reg  [7:0] lat_on = 8'd0, lat_off = 8'd0;
  reg [15:0] pend_on = 16'd0, pend_off = 16'd0;
  reg [15:0] active = 16'd0;
  reg  [7:0] overruns = 8'd0, passes = 8'd0;
  reg [15:0] pass_clk = 16'd0, pass_len = 16'd0;
  assign mix_en = r_en;

  // ---- the multiplier and its tag pipeline --------------------------------
  localparam T_NONE = 4'd0, T_ACC0 = 4'd1, T_ACC = 4'd2, T_ML = 4'd3,
             T_MR = 4'd4, T_OL = 4'd5, T_OR = 4'd6,
             T_EL = 4'd7, T_ER = 4'd8, T_RV = 4'd9;       // the sends (rev 0.49)
  reg signed [17:0] opa, opb;           // set by the sequencer for an issue
  reg         [3:0] tag_i;
  reg signed [17:0] ma, mb;
  reg signed [35:0] mp;
  reg         [3:0] tag1 = T_NONE, tag2 = T_NONE;
  always @(posedge clk) begin
    ma <= opa; mb <= opb; tag1 <= tag_i;
    mp <= ma * mb;     tag2 <= tag1;
  end

  reg signed [31:0] acc;
  reg signed [23:0] mixl, mixr;
  reg signed [23:0] s_el, s_er, s_rv;   // the sends (rev 0.49)
  reg signed [17:0] cl_q, cr_q;         // the voice's dry contributions, for them
  reg         [7:0] snd;                // its W7
  wire signed [17:0] vsamp = acc[31:14];

  function signed [17:0] sat18(input signed [23:0] x);
    sat18 = (x > 24'sd131071) ? 18'sd131071 : (x < -24'sd131072) ? -18'sd131072 : x[17:0];
  endfunction
  function signed [15:0] sat16(input signed [27:0] x);
    sat16 = (x > 28'sd32767) ? 16'sd32767 : (x < -28'sd32768) ? -16'sd32768 : x[15:0];
  endfunction

  // ---- stream lanes ------------------------------------------------------
  reg [19:0] wr0 = 20'd0, wr1 = 20'd0;
  reg [15:0] wlat0 = 16'd0, wlat1 = 16'd0;
  reg  [7:0] und0 = 8'd0, und1 = 8'd0;
  always @(posedge clk) begin
    if (BRINGUP != 0 && str_wr) begin   // the 65816 publishing a lane: g3_stream's (-BringUp)
      case (addr_q[3:0])
        4'h0: wlat0[7:0]  <= din;
        4'h1: wlat0[15:8] <= din;
        4'h2: wr0 <= {din[3:0], wlat0};
        4'h8: wlat1[7:0]  <= din;
        4'h9: wlat1[15:8] <= din;
        4'hA: wr1 <= {din[3:0], wlat1};
        default: ;
      endcase
    end
    if (mcu_wr_we) begin
      if (mcu_wr_lane) wr1 <= mcu_wr_val; else wr0 <= mcu_wr_val;
    end
  end

  // ---- the voice being worked on -------------------------------------------
  reg  [3:0] v;
  reg [18:0] base, len, lstart, rbase, rsize, rp;
  reg        w16, st2, loop, stream, lane, ph, is_head, adpcm;
  // IMA ADPCM: the decoder (W13 {index, predictor}, W14 {position in the
  // block, block address}). Its copy at the loop start lives only in the
  // voice RAM (W12, W15, rev 0.58): written there when the loop start is
  // reached, read back at the jump.
  reg signed [15:0] pred;
  reg  [6:0] aidx;
  reg [12:0] apos;
  reg [18:0] ablk;
  reg  [3:0] nib;
  reg        und = 1'b0;                 // set only by a refused fetch; X here skips an advance
  reg  [7:0] rrep, rcnt;                 // a loop's repeats (W6), and those left (W8)
  reg [19:0] step;
  reg  [8:0] gl, gr;
  reg [15:0] frac;
  reg [19:0] nf;
  reg signed [15:0] p0, p1, p2, p3;
  reg  [7:0] lo;
  reg  [2:0] n;
  reg        kon;
  reg [15:0] on_l;
  reg  [3:0] k;   // load steps 0..15, store steps 0..7
  reg        tz;                        // t == 0: the mirror weights are zero

  wire [4:0] t_sum = {1'b0, step[19:16]};
  wire [16:0] frac_sum = {1'b0, frac} + {1'b0, step[15:0]};
  wire [1:0] sh = {1'b0, w16} + {1'b0, st2};
  wire [18:0] fetch_addr = base + (nf[18:0] << sh);
  wire        past_end = (nf >= {1'b0, len});
  wire [18:0] lend   = (rsize == 19'd0) ? len : rsize;      // a plain voice's W6: the loop end
  wire        rep_ok = (rrep == 8'd0) | (rcnt != 8'd0);    // another time through the loop
  wire        ended = ~stream & (~loop | ~rep_ok) & (nf >= ({1'b0, len} + 20'd3));
  // streams: the ring, and the guard. rp is the voice's place in the ring:
  // 0 at keyon, +1 per frame read from it, back to 0 at its size, so slot 0
  // holds the first frame after the head (the ARM writes frame i at slot
  // (i - head_len) mod size).
  wire [18:0] ring_addr = rbase + (rp << sh);
  wire [18:0] rp_inc    = rp + 19'd1;
  wire [19:0] gdist  = (lane ? wr1 : wr0) - nf;

  // ---- IMA ADPCM: step table (a registered ROM), one nibble per decode ----
  reg [14:0] stp;
  always @(posedge clk) begin
    case (aidx)
      7'd0: stp <= 15'd7;      7'd1: stp <= 15'd8;      7'd2: stp <= 15'd9;      7'd3: stp <= 15'd10;
      7'd4: stp <= 15'd11;     7'd5: stp <= 15'd12;     7'd6: stp <= 15'd13;     7'd7: stp <= 15'd14;
      7'd8: stp <= 15'd16;     7'd9: stp <= 15'd17;     7'd10: stp <= 15'd19;    7'd11: stp <= 15'd21;
      7'd12: stp <= 15'd23;    7'd13: stp <= 15'd25;    7'd14: stp <= 15'd28;    7'd15: stp <= 15'd31;
      7'd16: stp <= 15'd34;    7'd17: stp <= 15'd37;    7'd18: stp <= 15'd41;    7'd19: stp <= 15'd45;
      7'd20: stp <= 15'd50;    7'd21: stp <= 15'd55;    7'd22: stp <= 15'd60;    7'd23: stp <= 15'd66;
      7'd24: stp <= 15'd73;    7'd25: stp <= 15'd80;    7'd26: stp <= 15'd88;    7'd27: stp <= 15'd97;
      7'd28: stp <= 15'd107;   7'd29: stp <= 15'd118;   7'd30: stp <= 15'd130;   7'd31: stp <= 15'd143;
      7'd32: stp <= 15'd157;   7'd33: stp <= 15'd173;   7'd34: stp <= 15'd190;   7'd35: stp <= 15'd209;
      7'd36: stp <= 15'd230;   7'd37: stp <= 15'd253;   7'd38: stp <= 15'd279;   7'd39: stp <= 15'd307;
      7'd40: stp <= 15'd337;   7'd41: stp <= 15'd371;   7'd42: stp <= 15'd408;   7'd43: stp <= 15'd449;
      7'd44: stp <= 15'd494;   7'd45: stp <= 15'd544;   7'd46: stp <= 15'd598;   7'd47: stp <= 15'd658;
      7'd48: stp <= 15'd724;   7'd49: stp <= 15'd796;   7'd50: stp <= 15'd876;   7'd51: stp <= 15'd963;
      7'd52: stp <= 15'd1060;  7'd53: stp <= 15'd1166;  7'd54: stp <= 15'd1282;  7'd55: stp <= 15'd1411;
      7'd56: stp <= 15'd1552;  7'd57: stp <= 15'd1707;  7'd58: stp <= 15'd1878;  7'd59: stp <= 15'd2066;
      7'd60: stp <= 15'd2272;  7'd61: stp <= 15'd2499;  7'd62: stp <= 15'd2749;  7'd63: stp <= 15'd3024;
      7'd64: stp <= 15'd3327;  7'd65: stp <= 15'd3660;  7'd66: stp <= 15'd4026;  7'd67: stp <= 15'd4428;
      7'd68: stp <= 15'd4871;  7'd69: stp <= 15'd5358;  7'd70: stp <= 15'd5894;  7'd71: stp <= 15'd6484;
      7'd72: stp <= 15'd7132;  7'd73: stp <= 15'd7845;  7'd74: stp <= 15'd8630;  7'd75: stp <= 15'd9493;
      7'd76: stp <= 15'd10442; 7'd77: stp <= 15'd11487; 7'd78: stp <= 15'd12635; 7'd79: stp <= 15'd13899;
      7'd80: stp <= 15'd15289; 7'd81: stp <= 15'd16818; 7'd82: stp <= 15'd18500; 7'd83: stp <= 15'd20350;
      7'd84: stp <= 15'd22385; 7'd85: stp <= 15'd24623; 7'd86: stp <= 15'd27086; 7'd87: stp <= 15'd29794;
      default: stp <= 15'd32767;
    endcase
  end
  // Three stages, a clock each (rev 0.30's first fit missed 96 MHz by 3.5 ns
  // with the table read, the adders and the clamp in one): the table's
  // output register, the difference, then the sum and its clamp. aidx only
  // changes several clocks before the next decode, so stp_q is always ready.
  reg [14:0] stp_q;
  reg [16:0] diff_r;
  always @(posedge clk) stp_q <= stp;
  wire [16:0] a_diff = {5'd0, stp_q[14:3]} + (nib[2] ? {2'd0, stp_q} : 17'd0)
                     + (nib[1] ? {3'd0, stp_q[14:1]} : 17'd0) + (nib[0] ? {4'd0, stp_q[14:2]} : 17'd0);
  wire signed [17:0] a_sum = nib[3] ? ($signed({{2{pred[15]}}, pred}) - $signed({1'b0, diff_r}))
                                    : ($signed({{2{pred[15]}}, pred}) + $signed({1'b0, diff_r}));
  wire signed [15:0] a_pred = (a_sum > 18'sd32767) ? 16'sh7FFF
                            : (a_sum < -18'sd32768) ? 16'sh8000 : a_sum[15:0];
  wire  [7:0] a_idx_sum = {1'b0, aidx} + (nib[2] ? {4'd0, nib[1:0], 1'b0} + 8'd2 : 8'hFF);
  wire  [6:0] a_idx = a_idx_sum[7] ? 7'd0 : (a_idx_sum > 8'd88) ? 7'd88 : a_idx_sum[6:0];
  wire [12:0] ab_len   = rbase[12:0];                 // W5: the block align, in bytes
  wire [13:0] a_spb    = {ab_len, 1'b0} - 14'd7;       // samples a block
  wire [12:0] apos_inc = apos + 13'd1;
  wire        a_wrap   = ({1'b0, apos_inc} == a_spb);
  wire [12:0] a_j      = apos - 13'd1;                // the nibble's number
  wire        a_hdr    = adpcm & (apos == 13'd0);
  wire        two_b    = w16 | a_hdr;                 // two bytes: 16-bit, or a header's predictor
  wire        starve = (gdist == 20'd0) | (gdist > {1'b0, rsize});
  // a fetch at the loop start of an ADPCM loop: the decoder state is copied
  // to W12 (in S_FB) and W15 (in S_FLO); nothing it reads changes between
  wire        snap = ~(stream & ~is_head) & ~(~stream & past_end) & adpcm & loop & (nf == {1'b0, lstart});

  localparam S_IDLE = 5'd0,  S_VCHK = 5'd1,  S_LD = 5'd2,   S_PH = 5'd3,
             S_FA = 5'd4,    S_FB = 5'd5,    S_FLO = 5'd6,  S_FHI = 5'd7,
             S_FSH = 5'd8,   S_END = 5'd9,   S_IP0 = 5'd10, S_IP1 = 5'd11,
             S_IP2 = 5'd12,  S_IP3 = 5'd13,  S_IP4 = 5'd14, S_W1 = 5'd15,
             S_W2 = 5'd16,   S_GL = 5'd17,   S_GR = 5'd18,  S_ST = 5'd19,
             S_NEXT = 5'd20, S_M0 = 5'd21,   S_M1 = 5'd22,  S_M2 = 5'd23,
             S_M3 = 5'd24,   S_M4 = 5'd25,   S_M5 = 5'd26,  S_FIX = 5'd27,
             S_AD = 5'd28,   S_AD2 = 5'd29, S_RS1 = 5'd30, S_RS2 = 5'd31;
  localparam S_FX0 = 7'd64, S_FX1 = 7'd65;          // the effects (rev 0.49)
  reg  [6:0] st = S_IDLE;
  reg  [8:0] master = 9'd0;

  // which voice word the load sequence asks for at step k
  function [3:0] ld_word(input [3:0] kk);
    case (kk)
      4'd0: ld_word = 4'd0;  4'd1: ld_word = 4'd1;  4'd2: ld_word = 4'd2;
      4'd3: ld_word = 4'd3;  4'd4: ld_word = 4'd4;  4'd5: ld_word = 4'd5;
      4'd6: ld_word = 4'd6;  4'd7: ld_word = 4'd8;  4'd8: ld_word = 4'd9;
      4'd9: ld_word = 4'd10; 4'd10: ld_word = 4'd11; 4'd11: ld_word = 4'd12;
      4'd12: ld_word = 4'd13; 4'd13: ld_word = 4'd14;
      default: ld_word = 4'd15;
    endcase
  endfunction

  // ---- the 2^(i/256) table, which the control engine reads (rev 0.53) ------
  reg [15:0] expr [0:255];                 // 32768 * 2^(i/256)
  initial $readmemh(EXP_FILE, expr);
  wire [7:0] cx_addr;
  reg [15:0] cx_rd;
  always @(posedge clk) cx_rd <= expr[cx_addr];
  // the envelope job: a pass's group of four voices, asked for as soon as
  // the pass is past them (the engine runs it alongside the rest of the
  // pass); the next pass waits at one of them only if the job isn't done
  reg        env_req = 1'b0;
  reg  [1:0] env_grp = 2'd0;
  wire       pass_go = (st == S_IDLE) & tick;

  // ---- port B address, the table address and multiplier issues ------------
  wire signed [17:0] m_sat = sat18((st == S_M3) ? mixr : mixl);   // one saturator for both sides
  always @* begin
    ab    = {v, 5'd0};
    we_b  = 1'b0;
    wd_b  = 32'd0;
    ra    = frac[15:8];
    opa   = 18'sd0;
    opb   = 18'sd0;
    tag_i = T_NONE;
    case (st)
      S_LD:  ab = {v, (envv[v] & (k == 4'd3)) ? 5'd21 : (envv[v] & (k == 4'd4)) ? 5'd22 : {1'b0, ld_word(k)}};
      S_FA:  ab = {v, 5'd12};               // a jump's copy, for S_RS1
      S_RS1: ab = {v, 5'd15};
      S_FB:  if (snap) begin ab = {v, 5'd12}; we_b = 1'b1; wd_b = {9'd0, aidx, pred}; end
      S_FLO: if (snap) begin ab = {v, 5'd15}; we_b = 1'b1; wd_b = {apos, ablk}; end
      S_ST: begin
        we_b = (k[2:0] != 3'd7) & ((k[2:0] != 3'd4) | stream);   // W12 a stream's, W15 never
        case (k[2:0])                       // the sends' products, under the stores
          3'd2: begin opa = cl_q; opb = {10'd0, snd[3:0], snd[3:0]}; tag_i = T_EL; end
          3'd3: begin opa = cr_q; opb = {10'd0, snd[3:0], snd[3:0]}; tag_i = T_ER; end
          3'd4: begin opa = cl_q; opb = {10'd0, snd[7:4], snd[7:4]}; tag_i = T_RV; end
          3'd5: begin opa = cr_q; opb = {10'd0, snd[7:4], snd[7:4]}; tag_i = T_RV; end
          default: ;
        endcase
        case (k[2:0])
          3'd0: begin ab = {v, 5'd8};  wd_b = {rcnt, 7'd0, ph, frac}; end
          3'd1: begin ab = {v, 5'd9};  wd_b = {12'd0, nf}; end
          3'd2: begin ab = {v, 5'd10}; wd_b = {p1, p0}; end
          3'd3: begin ab = {v, 5'd11}; wd_b = {p3, p2}; end
          3'd4: begin ab = {v, 5'd12}; wd_b = {13'd0, rp}; end
          3'd5: begin ab = {v, 5'd13}; wd_b = {9'd0, aidx, pred}; end
          3'd6: begin ab = {v, 5'd14}; wd_b = {apos, ablk}; end
          default: ab = {v, 5'd15};
        endcase
      end
      S_IP0: ab = {v, 5'd7};                // the sends, for the store steps
      // the history rotates a place each step (rev 0.57), so the sample is
      // always p0: one source for the multiplier, not four
      S_IP1: begin opa = p0; opb = $signed(rq[15:0]);  tag_i = T_ACC0; end
      S_IP2: begin opa = p0; opb = $signed(rq[31:16]); tag_i = T_ACC;  ra = 8'd0 - frac[15:8]; end
      S_IP3: begin opa = p0; opb = tz ? 18'sd0 : $signed(rq[31:16]); tag_i = T_ACC; ra = 8'd0 - frac[15:8]; end
      S_IP4: begin opa = p0; opb = tz ? 18'sd0 : $signed(rq[15:0]);  tag_i = T_ACC; end
      S_GL:  begin opa = vsamp; opb = {9'd0, gl}; tag_i = T_ML; end
      S_GR:  begin opa = vsamp; opb = {9'd0, gr}; tag_i = T_MR; end
      S_M2:  begin opa = m_sat; opb = {9'd0, master}; tag_i = T_OL; end
      S_M3:  begin opa = m_sat; opb = {9'd0, master}; tag_i = T_OR; end
      default: ;
    endcase
  end

  // ---- products land where their tag says ----------------------------------
  wire        fx_add, fx_side;
  wire signed [19:0] fx_d;
  wire        fx_l = fx_add & ~fx_side, fx_r = fx_add & fx_side;
  wire signed [23:0] add_l = fx_l ? {{4{fx_d[19]}}, fx_d} : mp[31:8];   // one adder a side
  wire signed [23:0] add_r = fx_r ? {{4{fx_d[19]}}, fx_d} : mp[31:8];
  always @(posedge clk) begin
    case (tag2)
      T_ACC0: acc  <= mp[31:0];
      T_ACC:  acc  <= acc + mp[31:0];
      T_OL:   out_l <= sat16(mp[35:8]);
      T_OR:   out_r <= sat16(mp[35:8]);
      T_EL:   s_el <= s_el + mp[31:8];
      T_ER:   s_er <= s_er + mp[31:8];
      T_RV:   s_rv <= s_rv + mp[32:9];
      default: ;
    endcase
    if (tag2 == T_ML) cl_q <= mp[25:8];
    if (tag2 == T_MR) cr_q <= mp[25:8];
    if (tag2 == T_ML || fx_l) mixl <= mixl + add_l;
    if (tag2 == T_MR || fx_r) mixr <= mixr + add_r;
    if (pass_go) begin
      mixl <= 24'sd0; mixr <= 24'sd0;
      s_el <= 24'sd0; s_er <= 24'sd0; s_rv <= 24'sd0;
    end
  end

  wire fx_done;
  generate if (LITE == 0) begin : g_fx
    hx_fx #(.UC_FILE(FX_FILE)) fx (
      .clk(clk), .pg_we(fx_wr & (addr_q[3:0] <= 4'h4)),
      .pg_a(addr_q[2:0]), .din(din),
      .start(st == S_FX0), .done(fx_done),
      .e_l(s_el), .e_r(s_er), .e_rv(s_rv),
      .add_v(fx_add), .add_side(fx_side), .add_d(fx_d),
      .m_req(fx_req), .m_addr(fx_addr), .m_we(fx_we), .m_wdata(fx_wdata),
      .m_ack(mx_ack), .m_rdata(mx_rdata));
  end else begin : g_nofx                  // LITE: no effects (done at once, nothing added)
    assign fx_done = 1'b1;
    assign fx_add = 1'b0; assign fx_side = 1'b0; assign fx_d = 20'sd0;
    assign fx_req = 1'b0; assign fx_addr = 19'd0; assign fx_we = 1'b0; assign fx_wdata = 8'd0;
  end endgenerate

  // ---- the sequencer ------------------------------------------------------
  always @(posedge clk) begin
    // register file: the 65816's side
    if (reg_wr) begin
      case (addr_q[3:0])
        4'h0: r_va <= din;
        4'h1: d0 <= din;
        4'h2: d1 <= din;
        4'h3: d2 <= din;
        4'h4: r_va <= r_va + 8'd1;
        4'h5: lat_on <= din;
        4'h7: lat_off <= din;
        4'h9: r_en <= din[0];
        4'hA: r_mtgt[7:0] <= din;
        4'hB: r_mtgt[8] <= din[0];
        default: ;
      endcase
    end
    // masks: a write in the same clock a pass latches them is kept, not lost
    begin : masks
      reg [15:0] on_new, off_new;
      on_new  = ((reg_wr && addr_q[3:0] == 4'h6) ? {din, lat_on}  : 16'd0) | tg_key;
      off_new = ((reg_wr && addr_q[3:0] == 4'h8) ? {din, lat_off} : 16'd0) | tg_off;
      if (pass_go) begin
        pend_on  <= on_new;
        pend_off <= off_new;
      end else begin
        pend_on  <= pend_on | on_new;
        pend_off <= pend_off | off_new;
      end
    end

    if (st != S_IDLE) pass_clk <= pass_clk + 16'd1;
    if (tick && st != S_IDLE && overruns != 8'hFF) overruns <= overruns + 8'd1;
    if (c_swe && c_sa == W_EDONE) env_req <= 1'b0;
    if (c_actclr) active[c_sv] <= 1'b0;    // a release has ended (the pass waits for its group)

    case (st)
      S_IDLE: if (pass_go) begin
        on_l     <= pend_on;
        active   <= active & ~pend_off & ~(c_actclr ? c_bit : 16'd0);
        v        <= 4'd0;
        pass_clk <= 16'd0;
        st       <= S_VCHK;
      end

      S_VCHK: if (!(env_req && v[3:2] == env_grp)) begin   // its group's job is done
        kon <= on_l[v];
        k   <= 4'd0;
        st  <= (on_l[v] | active[v]) ? S_LD : S_NEXT;
      end

      // ten words, one a clock; each arrives the clock after it is asked for
      S_LD: begin
        k <= k + 4'd1;
        case (k)
          4'd1: begin base <= qb[18:0]; w16 <= qb[24]; st2 <= qb[25]; loop <= qb[26];
                      stream <= qb[27]; lane <= qb[28]; adpcm <= qb[29]; end
          4'd2: len    <= qb[18:0];
          4'd3: lstart <= qb[18:0];
          4'd4: step   <= qb[19:0];
          4'd5: begin gl <= qb[8:0]; gr <= qb[24:16]; end
          4'd6: rbase  <= qb[18:0];
          4'd7: begin rsize <= qb[18:0]; rrep <= qb[31:24]; end
          4'd8: begin frac <= qb[15:0]; ph <= qb[16]; rcnt <= qb[31:24]; end
          4'd9: nf     <= qb[19:0];
          4'd10: begin p0 <= qb[15:0]; p1 <= qb[31:16]; end
          4'd11: begin p2 <= qb[15:0]; p3 <= qb[31:16]; end
          4'd12: rp <= qb[18:0];
          4'd13: begin pred <= qb[15:0]; aidx <= qb[22:16]; end
          4'd14: begin ablk <= qb[18:0]; apos <= qb[31:19]; st <= S_PH; end   // W15 isn't loaded
          default: ;
        endcase
      end

      S_PH: begin
        if (kon) begin
          active[v] <= 1'b1;
          frac <= 16'd0; nf <= 20'd0; ph <= 1'b0; rp <= 19'd0; rcnt <= rrep;
          pred <= 16'sd0; aidx <= 7'd0; apos <= 13'd0; ablk <= base;
          p0 <= 16'sd0; p1 <= 16'sd0; p2 <= 16'sd0; p3 <= 16'sd0;
          n  <= 3'd3;
          st <= S_FA;
        end else begin
          frac <= frac_sum[15:0];
          n    <= t_sum[2:0] + {2'd0, frac_sum[16]};
          st   <= (t_sum[2:0] + {2'd0, frac_sum[16]} == 3'd0) ? S_END : S_FA;
        end
      end

      S_FA: begin
        if (stream) begin
          is_head <= ~ph & ~past_end;
          if (ph | past_end) ph <= 1'b1;
        end else if (loop & (nf >= {1'b0, lend}) & rep_ok) begin
          nf <= {1'b0, lstart};
          if (rrep != 8'd0) rcnt <= rcnt - 8'd1;
        end
        // ADPCM: back to the loop start's decoder state, from W12 and W15
        st <= (~stream & adpcm & loop & (nf >= {1'b0, lend}) & rep_ok) ? S_RS1 : S_FB;
      end
      S_RS1: begin pred <= qb[15:0]; aidx <= qb[22:16]; st <= S_RS2; end
      S_RS2: begin ablk <= qb[18:0]; apos <= qb[31:19]; st <= S_FB; end

      S_FB: begin
        if (stream & ~is_head) begin
          if (starve) begin                 // the guard: silence, and hold the place
            p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
            und <= 1'b1;
            if (lane) begin if (und1 != 8'hFF) und1 <= und1 + 8'd1; end
            else      begin if (und0 != 8'hFF) und0 <= und0 + 8'd1; end
            st <= S_FSH;
          end else begin
            mr_addr <= ring_addr;
            mr_req  <= 1'b1;
            st      <= S_FLO;
          end
        end else if (~stream & past_end) begin
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
          st <= S_FSH;
        end else begin
          mr_addr <= ~adpcm ? fetch_addr
                   : a_hdr  ? ablk
                   : ablk + 19'd4 + {7'd0, a_j[12:1]};
          mr_req  <= 1'b1;
          st      <= S_FLO;
        end
      end

      S_FLO: if (mx_ack) begin
        if (two_b) begin
          lo      <= mx_rdata;
          mr_addr <= mr_addr + 19'd1;
          st      <= S_FHI;
        end else if (adpcm) begin           // a byte of nibbles, low one first
          mr_req <= 1'b0;
          nib    <= a_j[0] ? mx_rdata[7:4] : mx_rdata[3:0];
          st     <= S_AD;
        end else begin                      // 8-bit: unsigned, as WAV stores it
          mr_req <= 1'b0;
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata ^ 8'h80, 8'd0};
          st <= S_FSH;
        end
      end

      S_FHI: if (mx_ack) begin
        if (adpcm) begin                    // a block header: predictor, then index
          pred    <= {mx_rdata, lo};
          mr_addr <= mr_addr + 19'd1;
          st      <= S_FIX;
        end else begin
          mr_req <= 1'b0;
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata, lo};
          st <= S_FSH;
        end
      end

      S_FIX: if (mx_ack) begin              // the header's step index, clamped
        mr_req <= 1'b0;
        aidx   <= (mx_rdata > 8'd88) ? 7'd88 : mx_rdata[6:0];
        p0 <= p1; p1 <= p2; p2 <= p3; p3 <= pred;
        apos <= a_wrap ? 13'd0 : apos_inc;
        if (a_wrap) ablk <= ablk + {6'd0, ab_len};
        st <= S_FSH;
      end

      S_AD: begin                           // one nibble: the difference first
        diff_r <= a_diff;
        st     <= S_AD2;
      end

      S_AD2: begin                          // then the sum, clamped
        pred <= a_pred;
        aidx <= a_idx;
        p0 <= p1; p1 <= p2; p2 <= p3; p3 <= a_pred;
        apos <= a_wrap ? 13'd0 : apos_inc;
        if (a_wrap) ablk <= ablk + {6'd0, ab_len};
        st <= S_FSH;
      end

      S_FSH: begin                          // the sample is in; count it
        if (!und) nf <= nf + 20'd1;
        if (stream & ~is_head & ~und) rp <= (rp_inc == rsize) ? 19'd0 : rp_inc;
        und <= 1'b0;
        n  <= n - 3'd1;
        st <= (n == 3'd1) ? S_END : S_FA;
      end

      S_END: begin
        tz <= (frac[15:8] == 8'd0);
        if (ended) begin
          active[v] <= 1'b0;
          st <= S_NEXT;
        end else st <= S_IP0;
      end

      // table at t, then its mirror; four products issued back to back
      S_IP0: st <= S_IP1;
      // each step rotates the history; four put it back as it was
      S_IP1: begin snd <= qb[7:0]; p0 <= p1; p1 <= p2; p2 <= p3; p3 <= p0; st <= S_IP2; end
      S_IP2: begin p0 <= p1; p1 <= p2; p2 <= p3; p3 <= p0; st <= S_IP3; end
      S_IP3: begin p0 <= p1; p1 <= p2; p2 <= p3; p3 <= p0; st <= S_IP4; end
      S_IP4: begin p0 <= p1; p1 <= p2; p2 <= p3; p3 <= p0; st <= S_W1; end
      S_W1:  st <= S_W2;                    // last product lands at the end of W2
      S_W2:  st <= S_GL;
      S_GL:  st <= S_GR;
      S_GR:  begin k <= 4'd0; st <= S_ST; end
      S_ST: begin
        k <= k + 4'd1;
        if (k[2:0] == 3'd7) begin
          st <= S_NEXT;
          if (stream) begin if (lane) rd1 <= nf; else rd0 <= nf; end
        end
      end

      S_NEXT: if (!(v == {passes[1:0], 2'b11} && env_req)) begin   // (the last job still running: wait)
        v  <= v + 4'd1;
        st <= (v == 4'd15) ? S_FX0 : S_VCHK;
        if (LITE == 0 && v == {passes[1:0], 2'b11}) begin env_req <= 1'b1; env_grp <= passes[1:0]; end   // this pass's group: the engine's job (LITE: none)
      end

      // ---- the envelope engine: this pass's group, a voice at a time ----
      S_FX0: st <= S_FX1;
      S_FX1: if (fx_done) st <= S_M0;

      // master: step toward the target, let the last gains land, then scale
      S_M0: begin
        if (master < r_mtgt) master <= master + 9'd1;
        else if (master > r_mtgt) master <= master - 9'd1;
        st <= S_M1;
      end
      S_M1: st <= S_M2;
      S_M2: st <= S_M3;
      S_M3: st <= S_M4;
      S_M4: st <= S_M5;
      S_M5: begin
        pass_len <= pass_clk;
        passes   <= passes + 8'd1;
        st       <= S_IDLE;
      end

      default: st <= S_IDLE;
    endcase
  end

  // ---- the handles (rev 0.41), and the control engine's requests (rev 0.53) --
  // A play, a steer or a stop is a request in a queue the control engine
  // (hx_mctl.v, mctl.asm) takes in order; what the 65816 must see at once is
  // done here: a play's voice is picked and reserved, and tg_last answers, in
  // the write's clock; a steer's match is decided, and s_last answers.
  // The records (rev 0.59): 8 KB of the second bus, $7E000-$7FFFF, at
  // {handle, word, byte}, not 8 M9K. Above the FMV rings (they end by
  // $7C600) and the data region (it ends at $7E000), so nothing else
  // writes there. The 65816 stages a word's bytes 0-2 ($3C6A-$3C6C) and its
  // byte 3 ($3C6D) moves the word to hb, whose four bytes go out ahead of
  // the mixer's next accesses: the next word's byte 3 is four writes, over
  // 100 clocks, later, and the mixer gives up a byte's access each. The
  // engine's LDH reads its word's four bytes only while the mixer leaves the
  // port idle, so a play never lengthens a pass; a pending write goes first,
  // so a record written and then played is read as written.
  reg  [7:0] th = 8'd0;                    // the write pointer: handle, word
  reg  [2:0] tw = 3'd0;
  wire [10:0] h_ra;                        // the engine reads them
  wire       h_rq;                         // an LDH in the engine's X
  reg [31:0] hq = 32'd0;
  reg        h_ok = 1'b0;                  // hq holds the word: the LDH finishes
  reg        hr_on = 1'b0, hw_p = 1'b0;    // a word to read, a word to write
  reg  [7:0] td0 = 8'd0, td1 = 8'd0, td2 = 8'd0;
  wire       hw_cap = tg_wr & (addr_q[3:0] == 4'hD);
  always @(posedge clk) begin
    h_ok <= 1'b0;
    if (h_rq & ~hr_on & ~h_ok) begin hr_on <= 1'b1; hr_k <= 2'd0; hr_a <= h_ra; end
    if (~ho) begin
      if (hw_p & (~mf_req | mx_ack_in)) begin ho <= 1'b1; ho_we <= 1'b1; end
      else if (hr_on & ~hw_p & ~mf_req) begin ho <= 1'b1; ho_we <= 1'b0; end
    end else if (mx_ack_in) begin
      ho <= 1'b0;
      if (ho_we) begin
        hb   <= {8'd0, hb[31:8]};
        hb_k <= hb_k + 2'd1;
        if (hb_k == 2'd3) hw_p <= 1'b0;
      end
      else begin
        hq   <= {mx_rdata, hq[31:8]};
        hr_k <= hr_k + 2'd1;
        if (hr_k == 2'd3) begin hr_on <= 1'b0; h_ok <= 1'b1; end
      end
    end
    if (hw_cap) begin hw_p <= 1'b1; hb <= {din, td2, td1, td0}; hb_a <= {th, tw}; hb_k <= 2'd0; end
  end

  reg  [8:0] volo = 9'd0;
  reg  [7:0] pano = 8'd0;
  reg        volo_on = 1'b0, pano_on = 1'b0;
  reg [15:0] pito = 16'd0;                 // the pitch override, 2.14 (rev 0.45)
  reg        pito_on = 1'b0;
  reg  [7:0] sndo = 8'd0;                  // the send override (rev 0.49)
  reg        sndo_on = 1'b0;
  reg  [7:0] s_h = 8'd0, s_pan = 8'd0;     // steering (rev 0.50): handle, pan,
  reg  [8:0] s_vol = 9'd0;                 //   volume,
  reg [15:0] s_rat = 16'd0;                //   ratio
  reg  [7:0] s_last = 8'd0;                //   $00 made, $FF ignored
  reg  [7:0] dropped = 8'd0, tg_last = 8'hFF;
  // each voice's handle, written by a play (rev 0.57: two small block RAMs,
  // not 128 registers and their 16-way read muxes). One is read at a steer's
  // voice, so the steer's check and its push land the clock after its write;
  // the other at the control engine's voice, whose LDS of S_VH takes a third
  // clock for it (hx_mctl.v). The 65816's read-back (+E/+F) is a bring-up
  // tool, read from the steer's copy.
  reg  [7:0] vh_s [0:15];
  reg  [7:0] vh_e [0:15];
  reg  [7:0] vh_sq = 8'd0, vh_eq = 8'd0;
  reg        vh_we;
  reg  [3:0] vh_wa;
  reg  [7:0] vh_wd;
  reg  [3:0] vh_sel = 4'd0;
  reg        st_pend = 1'b0;               // a steer was written last clock
  reg  [3:0] st_vr = 4'd0;                 //   for this voice
  wire [3:0] vh_sra = st_pend ? st_vr : (BRINGUP != 0) ? vh_sel : din[3:0];
  always @(posedge clk) begin
    if (vh_we) begin vh_s[vh_wa] <= vh_wd; vh_e[vh_wa] <= vh_wd; end
    vh_sq <= vh_s[(fx_wr && addr_q[3:0] == 4'hF) ? din[3:0] : vh_sra];
    vh_eq <= vh_e[c_sv];
  end
  wire [7:0] vh_q = vh_sq;
  reg [15:0] vhv = 16'd0;                  // voices whose vh is a play's (a 65816 key-on forgets it)
  integer vi;
  initial for (vi = 0; vi < 16; vi = vi + 1) begin vh_s[vi] = 8'd0; vh_e[vi] = 8'd0; end
  reg [15:0] resv = 16'd0;                 // taken by a play, until the engine keys it on

  wire [15:0] t_busy = active | pend_on | resv;
  wire [15:0] t_free = ~t_busy & 16'hFFF8;
  reg  [4:0] t_pick;                       // the lowest free voice; bit 4: none
  integer pj;
  always @* begin
    t_pick = 5'h10;
    for (pj = 15; pj >= 0; pj = pj - 1) if (t_free[pj]) t_pick = pj[4:0];
  end
  wire [3:0] st_v = st_vr;                 // a steer's voice, as it was written
  wire       st_ok = vhv[st_v] & (vh_sq == s_h);   // the clock after the write

  // the queue: 16 requests of two words. Word 0 [31:30] the type (0 play, 1
  // steer, 2 stop), [29:26] the voice, [25:18] the handle, [17:9] the volume,
  // [8] it's an override, [7:0] the pan; word 1 [31] the pan's an override,
  // [30] the pitch's, [29] the send's, [23:16] the send, [15:0] the ratio
  reg [63:0] rq_mem [0:15];
  reg  [3:0] rq_w = 4'd0, rq_r = 4'd0;
  reg  [4:0] rq_n = 5'd0;
  // the handle RAMs' write: a play that takes a voice (as below)
  always @* begin
    vh_we = tg_wr && addr_q[3:0] == 4'h0 && !t_pick[4] && rq_n != 5'd16;
    vh_wa = t_pick[3:0];
    vh_wd = din;
  end
  reg [63:0] rq_q;
  reg        rq_push;
  reg [63:0] rq_d;
  always @* begin
    rq_push = 1'b0;
    rq_d    = 64'd0;
    if (tg_wr && addr_q[3:0] == 4'h0 && !t_pick[4] && rq_n != 5'd16) begin
      rq_push = 1'b1;
      rq_d = {pano_on, pito_on, sndo_on, 5'd0, sndo, pito,
              2'b00, t_pick[3:0], din, volo, volo_on, pano};
    end else if (tg_wr && addr_q[3:0] == 4'h4 && rq_n != 5'd16) begin
      rq_push = 1'b1;
      rq_d = {32'd0, 2'b10, 4'd0, din, 18'd0};
    end else if (st_pend && st_ok && rq_n != 5'd16) begin
      rq_push = 1'b1;
      rq_d = {3'b110, 5'd0, 8'd0, s_rat, 2'b01, st_v, s_h, s_vol, 1'b1, s_pan};
    end
  end
  always @(posedge clk) begin
    if (rq_push) rq_mem[rq_w] <= rq_d;
    rq_q <= rq_mem[rq_r];
  end

  // ---- the control engine --------------------------------------------------
  wire        c_idle;
  reg  [31:0] c_srd;
  wire        c_pop = c_swe & (c_sa == W_POP);
  assign      c_gnt = c_req & ~we_a;       // a 65816 write this clock goes first
  always @* begin
    case (c_sa)
      5'd0: c_srd = {30'd0, rq_n != 5'd0, env_req};
      5'd1: c_srd = {30'd0, env_grp};
      5'd2: c_srd = {16'd0, active & envv};
      5'd3: c_srd = rq_q[31:0];
      5'd4: c_srd = rq_q[63:32];
      5'd5: c_srd = {16'd0, relq};
      5'd6: c_srd = {16'd0, venv};
      5'd7: c_srd = {23'd0, vhv[c_sv], vh_eq};   // the RAM's: LDS takes a third clock for it
      default: c_srd = 32'd0;
    endcase
  end
  generate if (LITE == 0) begin : g_ctl
    hx_mctl #(.UC_FILE(CTL_FILE)) ctl (
      .clk(clk),
      .va_req(c_req), .va_we(c_we), .va_addr(c_addr), .va_wd(c_wd), .va_gnt(c_gnt), .va_rd(qa_raw),
      .h_addr(h_ra), .h_rd(hq), .h_rq(h_rq), .h_ok(h_ok),
      .x_addr(cx_addr), .x_rd(cx_rd),
      .s_addr(c_sa), .s_voice(c_sv), .s_wd(c_swd), .s_we(c_swe), .s_rd(c_srd),
      .jobs(env_req | (rq_n != 5'd0)), .idle(c_idle));
  end else begin : g_noctl                 // LITE: no control engine (idle, touching nothing)
    assign c_req = 1'b0; assign c_we = 1'b0; assign c_addr = 9'd0; assign c_wd = 32'd0;
    assign h_ra = 11'd0; assign h_rq = 1'b0; assign cx_addr = 8'd0;
    assign c_sa = 5'd0; assign c_sv = 4'd0; assign c_swd = 32'd0; assign c_swe = 1'b0; assign c_idle = 1'b1;
  end endgenerate
  // waiting for the engine: the bench's "the 65816 waits for the play machine"
  wire ctl_busy = (rq_n != 5'd0) | ~c_idle;

  always @(posedge clk) begin
    tg_key <= 16'd0;                       // one clock: the masks block takes it
    tg_off <= 16'd0;
    resv   <= resv & ~tg_key;              // the clock the key-on reaches pend_on
    if (c_swe) begin
      case (c_sa)
        W_KEYON:  tg_key <= c_bit;
        W_KEYOFF: tg_off <= c_bit;
        W_ENV:    begin envv[c_sv] <= c_swd[0]; venv[c_sv] <= c_swd[1]; end
        default: ;
      endcase
    end
    if (rq_push & ~c_pop) rq_n <= rq_n + 5'd1;
    else if (c_pop & ~rq_push) rq_n <= rq_n - 5'd1;
    if (rq_push) rq_w <= rq_w + 4'd1;
    if (c_pop) rq_r <= rq_r + 4'd1;
    if (reg_wr && addr_q[3:0] == 4'h6) begin   // the 65816's own key-on
      vhv  <= vhv & ~{din, lat_on};
      envv <= envv & ~{din, lat_on};
      venv <= venv & ~{din, lat_on};
    end
    begin : relq_b                         // releases: asked by a stop, served by the engine
      reg [15:0] r;
      r = relq;
      if (c_swe && c_sa == W_RELSET) r = r | c_bit;
      if (c_swe && c_sa == W_RELCLR) r = r & ~c_bit;
      if (reg_wr && addr_q[3:0] == 4'h6) r = r & ~{din, lat_on};
      relq <= r;
    end
    if (fx_wr && addr_q[3:0] == 4'h5) begin sndo <= din; sndo_on <= 1'b1; end
    if (fx_wr) begin                       // steering (rev 0.50)
      case (addr_q[3:0])
        4'h8: s_h <= din;
        4'h9: s_pan <= din;
        4'hA: s_vol[7:0] <= din;
        4'hB: s_vol[8] <= din[0];
        4'hC: s_rat[7:0] <= din;
        4'hD: s_rat[15:8] <= din;
        default: ;
      endcase
    end
    st_pend <= fx_wr && addr_q[3:0] == 4'hF;
    if (fx_wr && addr_q[3:0] == 4'hF) st_vr <= din[3:0];
    if (st_pend) s_last <= (st_ok && rq_n != 5'd16) ? 8'h00 : 8'hFF;
    if (tg_wr) begin
      case (addr_q[3:0])
        4'h0: begin                        // a play: the voice now, the rest by the engine
          volo_on <= 1'b0; pano_on <= 1'b0; pito_on <= 1'b0; sndo_on <= 1'b0;
          if (t_pick[4] || rq_n == 5'd16) begin
            if (dropped != 8'hFF) dropped <= dropped + 8'd1;
            tg_last <= 8'hFF;
          end else begin
            resv[t_pick[3:0]] <= 1'b1;
            vhv[t_pick[3:0]]  <= 1'b1;
            tg_last <= {4'd0, t_pick[3:0]};
          end
        end
        4'h1: volo[7:0] <= din;
        4'h2: begin volo[8] <= din[0]; volo_on <= 1'b1; end
        4'h3: begin pano <= din; pano_on <= 1'b1; end
        4'h5: pito[7:0] <= din;
        4'h6: begin pito[15:8] <= din; pito_on <= 1'b1; end
        4'h7: dropped <= 8'd0;
        4'h8: th <= din;
        4'h9: tw <= din[2:0];
        4'hA: td0 <= din;
        4'hB: td1 <= din;
        4'hC: td2 <= din;
        4'hD: begin tw <= tw + 3'd1; if (tw == 3'd7) th <= th + 8'd1; end
        4'hE: vh_sel <= din[3:0];
        default: ;
      endcase
    end
  end

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (pg_t)
    case (addr_q[3:0])
      4'h0: dout = (LITE != 0) ? 8'hFF : tg_last;   // LITE: every play is dropped (not "voice 0", the music's)
      4'h7: dout = dropped;
      4'hF: dout = (BRINGUP == 0) ? 8'h00 : vh_q;   // a bring-up tool (rev 0.57)
      default: dout = 8'h00;
    endcase
    else if (pg_f && addr_q[3:0] == 4'hF) dout = s_last;   // steering (rev 0.50)
    else if (pg_s)
    case (addr_q[3:0])
      4'h0: dout = (BRINGUP == 0) ? 8'h00 : wr0[7:0];
      4'h1: dout = (BRINGUP == 0) ? 8'h00 : wr0[15:8];
      4'h2: dout = (BRINGUP == 0) ? 8'h00 : {4'd0, wr0[19:16]};
      4'h3: dout = rd0[7:0];
      4'h4: dout = rd0[15:8];
      4'h5: dout = {4'd0, rd0[19:16]};
      4'h6: dout = und0;
      4'h8: dout = (BRINGUP == 0) ? 8'h00 : wr1[7:0];
      4'h9: dout = (BRINGUP == 0) ? 8'h00 : wr1[15:8];
      4'hA: dout = (BRINGUP == 0) ? 8'h00 : {4'd0, wr1[19:16]};
      4'hB: dout = rd1[7:0];
      4'hC: dout = rd1[15:8];
      4'hD: dout = {4'd0, rd1[19:16]};
      4'hE: dout = und1;
      default: dout = 8'h00;
    endcase
    else
    case (addr_q[3:0])
      4'h0: dout = r_va;
      4'h1: dout = (BRINGUP == 0) ? 8'h00 : qa[7:0];     // voice words read back: test ROMs (-BringUp)
      4'h2: dout = (BRINGUP == 0) ? 8'h00 : qa[15:8];
      4'h3: dout = (BRINGUP == 0) ? 8'h00 : qa[23:16];
      4'h4: dout = (BRINGUP == 0) ? 8'h00 : qa[31:24];
      4'h5: dout = active[7:0] | pend_on[7:0] | resv[7:0];   // with the key-ons not applied yet
      4'h6: dout = active[15:8] | pend_on[15:8] | resv[15:8];
      4'h9: dout = {6'd0, (st != S_IDLE), r_en};
      4'hA: dout = r_mtgt[7:0];
      4'hB: dout = {7'd0, r_mtgt[8]};
      4'hC: dout = overruns;
      4'hD: dout = (BRINGUP != 0) ? pass_len[7:0] : 8'h00;
      4'hE: dout = (BRINGUP != 0) ? pass_len[15:8] : 8'h00;
      4'hF: dout = (BRINGUP != 0) ? passes : 8'h00;
      default: dout = 8'h00;
    endcase
  end

endmodule
