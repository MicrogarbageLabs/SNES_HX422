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
//           the address. R +1..4 read the word at the address.
//    +5/+6  W keyon mask, low then high (the high write applies it, at the
//           next pass, so a stereo pair starts in the same frame);
//           R the active mask
//    +7/+8  W keyoff mask, the same way. Keyon wins over keyoff.
//    +9     R/W bit 0 enable (the DAC stage starts on it); R bit 1 mid-pass
//    +A/+B  R/W master target, 9 bits (low, then bit 8); 256 = unity
//    +C     R passes that overran their frame (saturating)
//    +D/+E  R clocks the last pass took (of 2,048)
//    +F     R passes completed (wraps): proof the mixer is running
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
//           publishes it. R +0..2 the write index.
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
  parameter ROM_FILE = "hx_mix_rom.hex",
  parameter EXP_FILE = "hx_mix_exp.hex",
  parameter FX_FILE  = "hx_fx_ucode.hex"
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
  input             mx_ack,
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
  wire   tg_wr   = wr_end & reg_hit & pg_t;
  wire   fx_wr   = wr_end & reg_hit & pg_f;

  // the mixer's own fetches, and the effects' when they run (never both)
  reg        mr_req = 1'b0;
  reg [18:0] mr_addr = 19'd0;
  wire       fx_req, fx_we;
  wire [18:0] fx_addr;
  assign mx_req   = mr_req | fx_req;
  assign mx_addr  = fx_req ? fx_addr : mr_addr;
  assign mx_we    = fx_req & fx_we;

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
  reg        tg_we;
  reg [15:0] tg_key = 16'd0;                // the play machine's key-on, one clock
  reg [15:0] tg_off = 16'd0;                // a stop by handle's key-off, one clock (rev 0.44)
  reg [15:0] envv = 16'd0, venv = 16'd0;   // envelope voices; with a volume envelope (rev 0.46)
  reg [15:0] relq = 16'd0;                 // their releases asked by a stop
  reg  [8:0] tg_va;
  reg [31:0] tg_wd;
  wire       tg_wa = tg_we & ~we_a;
  wire [8:0] pa_addr = tg_wa ? tg_va : {r_va[7:4], 1'b0, r_va[3:0]};
  reg [31:0] qa_raw;
  reg        qa_mine = 1'b1;
  // one address, one write enable, one datum: Quartus maps a port with two
  // write addresses to logic, not to the block RAM
  wire        pa_we = we_a | tg_wa;
  wire [31:0] pa_wd = we_a ? {din, d2, d1, d0} : tg_wd;
  always @(posedge clk) begin                       // port A
    if (pa_we) vram[pa_addr] <= pa_wd;
    qa_raw  <= vram[pa_addr];
    qa_mine <= ~tg_wa;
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
    if (str_wr) begin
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
  // block, block address}) and its copy at the loop start (W12, W15)
  reg signed [15:0] pred, spred;
  reg  [6:0] aidx, sidx;
  reg [12:0] apos, spos;
  reg [18:0] ablk, sblk;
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

  localparam S_IDLE = 5'd0,  S_VCHK = 5'd1,  S_LD = 5'd2,   S_PH = 5'd3,
             S_FA = 5'd4,    S_FB = 5'd5,    S_FLO = 5'd6,  S_FHI = 5'd7,
             S_FSH = 5'd8,   S_END = 5'd9,   S_IP0 = 5'd10, S_IP1 = 5'd11,
             S_IP2 = 5'd12,  S_IP3 = 5'd13,  S_IP4 = 5'd14, S_W1 = 5'd15,
             S_W2 = 5'd16,   S_GL = 5'd17,   S_GR = 5'd18,  S_ST = 5'd19,
             S_NEXT = 5'd20, S_M0 = 5'd21,   S_M1 = 5'd22,  S_M2 = 5'd23,
             S_M3 = 5'd24,   S_M4 = 5'd25,   S_M5 = 5'd26,  S_FIX = 5'd27,
             S_AD = 5'd28,   S_AD2 = 5'd29;
  // the envelope engine (rev 0.46)
  localparam S_E0 = 6'd30,  S_EL = 6'd31,  S_EA = 6'd32,  S_EB = 6'd33,
             S_EC = 6'd34,  S_ED = 6'd35,  S_EE = 6'd36,  S_EF = 6'd37,
             S_EG = 6'd38,  S_EH = 6'd39,  S_EI = 6'd40,  S_EJ = 6'd41,
             S_EK = 6'd42,  S_ER0 = 6'd43, S_ER1 = 6'd44, S_ER2 = 6'd45,
             S_ER3 = 6'd46, S_EG0 = 6'd47, S_EG1 = 6'd48, S_EG2 = 6'd49,
             S_EG3 = 6'd50, S_EP0 = 6'd51, S_EP1 = 6'd52, S_EP2 = 6'd53,
             S_EP3 = 6'd54, S_EP4 = 6'd55, S_EP5 = 6'd56, S_EP6 = 6'd57,
             S_EP7 = 6'd58, S_EP8 = 6'd59, S_ES = 6'd60,  S_EN = 6'd61,
             S_EJ1 = 6'd62, S_EJ2 = 6'd63;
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

  // ---- the envelope engine's state (rev 0.46) ---------------------------------
  localparam [19:0] EFULL = 20'h80000;
  reg  [1:0] ej = 2'd0;                    // the voice of this pass's group
  wire [3:0] ev = {passes[1:0], ej};
  reg  [4:0] ek;
  reg        e_loop, e_fore, e_rel, e_neg;
  reg [18:0] e_len, e_ls, e_le, e_span;
  reg  [7:0] e_reps, e_left;
  reg [19:0] e_nf, e_lvl, e_q;
  reg  [1:0] e_ph, e_ph2;
  reg [19:0] e_w3, e_w21;                  // W3's step; the step the pass will take
  reg [17:0] e_w4, e_w22;                  // W4's gains {gr, gl}; the gains it will take
  reg [31:0] e_h6, e_h7;
  reg [15:0] e_tl, e_tau, e_dw;
  reg [27:0] e_tot, e_done;
  reg [28:0] e_rem;
  reg  [3:0] e_dc;
  reg [20:0] e_ramp, e_pinc;
  // the stage step, one shared pipeline: issue {r, d}; the result two clocks on
  reg  [6:0] ei_r = 7'd0;
  reg [15:0] ei_d = 16'd0;
  reg [19:0] ei_md;
  reg  [3:0] ei_e;                         // the shift, a stage behind the issue
  reg [20:0] einc;
  wire [19:0] ei_mdw = {1'b0, ei_d, 3'd0} + (ei_r[0] ? {4'd0, ei_d} : 20'd0)
                     + (ei_r[1] ? {3'd0, ei_d, 1'b0} : 20'd0) + (ei_r[2] ? {2'd0, ei_d, 2'b0} : 20'd0);
  wire [35:0] ei_x = {16'd0, ei_md} << ei_e;
  always @(posedge clk) begin
    ei_md <= ei_mdw;
    ei_e  <= ei_r[6:3];
    einc  <= (ei_x[35:20] != 16'd0) ? 21'h100000 : {1'b0, ei_x[19:0]};
  end
  reg  [9:0] e_e;
  reg  [8:0] e_gle, e_gre;
  reg  [7:0] e_idx;
  reg  [2:0] e_oct;
  reg [15:0] e_exq;
  reg [19:0] em_a = 20'd0, em_b = 20'd0;   // the engine's multiplier: issue, then two clocks
  reg [39:0] em_p;
  always @(posedge clk) em_p <= em_a * em_b;
  reg [15:0] expr [0:255];                 // 32768 * 2^(i/256)
  initial $readmemh(EXP_FILE, expr);
  always @(posedge clk) e_exq <= expr[e_idx];
  reg [15:0] e_rclr = 16'd0;               // a release served: clear its ask (one clock)
  wire [1:0] e_vm = e_h6[31:30], e_pm = e_h7[31:30];

  // the words an update reads, in order
  function [4:0] ew_word(input [4:0] kk);
    case (kk)
      5'd0: ew_word = 5'd0;   5'd1: ew_word = 5'd1;   5'd2: ew_word = 5'd2;
      5'd3: ew_word = 5'd3;   5'd4: ew_word = 5'd4;   5'd5: ew_word = 5'd6;
      5'd6: ew_word = 5'd8;   5'd7: ew_word = 5'd9;   5'd8: ew_word = 5'd16;
      5'd9: ew_word = 5'd17;  5'd10: ew_word = 5'd18; 5'd11: ew_word = 5'd19;
      default: ew_word = 5'd20;
    endcase
  endfunction
  // (a stage's step: r = 127 - code, ((8 + r[2:0]) * d) << r[6:3], at most 2^20)
  wire [1:0]  e_pha = e_rel ? 2'd3 : e_ph;                 // a release asked comes first
  wire [6:0]  e_code = (e_pha == 2'd0) ? e_h6[29:23] : (e_pha == 2'd1) ? e_h6[22:16] : e_h6[6:0];
  wire [15:0] e_d    = e_vm[1] ? e_dw : 16'd1;
  wire [19:0] e_sl   = {1'b0, e_h6[15:8], 11'd0};
  wire [20:0] e_nl   = {1'b0, e_lvl} + einc;
  wire [20:0] e_nq   = {1'b0, e_q} + e_pinc;
  wire signed [8:0] e_dif = $signed({e_h7[7], e_h7[7:0]}) - $signed({e_h7[15], e_h7[15:8]});
  wire [17:0] e_x0 = {{2{e_h7[15]}}, e_h7[15:8], 8'd0} + 18'd65536 + (e_neg ? (18'd0 - {1'b0, em_p[16:0]}) : {1'b0, em_p[16:0]});
  wire [19:0] e_stv = em_p[33:14];

  // ---- port B address, the table address and multiplier issues ------------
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
      S_EL:  ab = {ev, ew_word(ek)};
      S_ES: begin
        we_b = 1'b1;
        case (ek[2:0])
          3'd0: begin ab = {ev, 5'd18}; wd_b = {10'd0, e_ph, e_lvl}; end
          3'd1: begin ab = {ev, 5'd19}; wd_b = {12'd0, e_q}; end
          3'd2: begin ab = {ev, 5'd20}; wd_b = {16'd0, e_tau}; end
          3'd3: begin ab = {ev, 5'd21}; wd_b = {12'd0, e_w21}; end
          default: begin ab = {ev, 5'd22}; wd_b = {7'd0, e_w22[17:9], 7'd0, e_w22[8:0]}; end
        endcase
      end
      S_ST: begin
        we_b = 1'b1;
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
          3'd4: begin ab = {v, 5'd12}; wd_b = stream ? {13'd0, rp} : {9'd0, sidx, spred}; end
          3'd5: begin ab = {v, 5'd13}; wd_b = {9'd0, aidx, pred}; end
          3'd6: begin ab = {v, 5'd14}; wd_b = {apos, ablk}; end
          default: begin ab = {v, 5'd15}; wd_b = {spos, sblk}; end
        endcase
      end
      S_IP0: ab = {v, 5'd7};                // the sends, for the store steps
      S_IP1: begin opa = p0; opb = $signed(rq[15:0]);  tag_i = T_ACC0; end
      S_IP2: begin opa = p1; opb = $signed(rq[31:16]); tag_i = T_ACC;  ra = 8'd0 - frac[15:8]; end
      S_IP3: begin opa = p2; opb = tz ? 18'sd0 : $signed(rq[31:16]); tag_i = T_ACC; ra = 8'd0 - frac[15:8]; end
      S_IP4: begin opa = p3; opb = tz ? 18'sd0 : $signed(rq[15:0]);  tag_i = T_ACC; end
      S_GL:  begin opa = vsamp; opb = {9'd0, gl}; tag_i = T_ML; end
      S_GR:  begin opa = vsamp; opb = {9'd0, gr}; tag_i = T_MR; end
      S_M2:  begin opa = sat18(mixl); opb = {9'd0, master}; tag_i = T_OL; end
      S_M3:  begin opa = sat18(mixr); opb = {9'd0, master}; tag_i = T_OR; end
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
    if (st == S_IDLE && tick) begin
      mixl <= 24'sd0; mixr <= 24'sd0;
      s_el <= 24'sd0; s_er <= 24'sd0; s_rv <= 24'sd0;
    end
  end

  wire fx_done;
  hx_fx #(.UC_FILE(FX_FILE)) fx (
    .clk(clk), .pg_we(fx_wr & (addr_q[3:0] <= 4'h4)),
    .pg_a(addr_q[2:0]), .din(din),
    .start(st == S_FX0), .done(fx_done),
    .e_l(s_el), .e_r(s_er), .e_rv(s_rv),
    .add_v(fx_add), .add_side(fx_side), .add_d(fx_d),
    .m_req(fx_req), .m_addr(fx_addr), .m_we(fx_we), .m_wdata(mx_wdata),
    .m_ack(mx_ack), .m_rdata(mx_rdata));

  // ---- the sequencer ------------------------------------------------------
  always @(posedge clk) begin
    e_rclr <= 16'd0;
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
      if (st == S_IDLE && tick) begin
        pend_on  <= on_new;
        pend_off <= off_new;
      end else begin
        pend_on  <= pend_on | on_new;
        pend_off <= pend_off | off_new;
      end
    end

    if (st != S_IDLE) pass_clk <= pass_clk + 16'd1;
    if (tick && st != S_IDLE && overruns != 8'hFF) overruns <= overruns + 8'd1;

    case (st)
      S_IDLE: if (tick) begin
        on_l     <= pend_on;
        active   <= active & ~pend_off;
        v        <= 4'd0;
        pass_clk <= 16'd0;
        st       <= S_VCHK;
      end

      S_VCHK: begin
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
          4'd12: begin rp <= qb[18:0]; spred <= qb[15:0]; sidx <= qb[22:16]; end
          4'd13: begin pred <= qb[15:0]; aidx <= qb[22:16]; end
          4'd14: begin ablk <= qb[18:0]; apos <= qb[31:19]; end
          4'd15: begin sblk <= qb[18:0]; spos <= qb[31:19]; st <= S_PH; end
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
          if (adpcm) begin                  // back to the loop start's decoder state
            pred <= spred; aidx <= sidx; apos <= spos; ablk <= sblk;
          end
        end
        st <= S_FB;
      end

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
          if (adpcm & loop & (nf == {1'b0, lstart})) begin   // remember the loop start
            spred <= pred; sidx <= aidx; spos <= apos; sblk <= ablk;
          end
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
      S_IP1: begin snd <= qb[7:0]; st <= S_IP2; end
      S_IP2: st <= S_IP3;
      S_IP3: st <= S_IP4;
      S_IP4: st <= S_W1;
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

      S_NEXT: begin
        v  <= v + 4'd1;
        st <= (v == 4'd15) ? S_E0 : S_VCHK;
        ej <= 2'd0;
      end

      // ---- the envelope engine: this pass's group, a voice at a time ----
      S_E0: begin
        ek <= 5'd0;
        st <= (active[ev] & envv[ev]) ? S_EL : S_EN;
      end
      S_EL: begin                           // thirteen words; each lands the clock after
        ek <= ek + 5'd1;
        case (ek)
          5'd1:  e_loop <= qb[26];
          5'd2:  e_len <= qb[18:0];
          5'd3:  e_ls <= qb[18:0];
          5'd4:  e_w3 <= qb[19:0];
          5'd5:  e_w4 <= {qb[24:16], qb[8:0]};
          5'd6:  begin e_le <= qb[18:0]; e_reps <= qb[31:24]; end
          5'd7:  e_left <= qb[31:24];
          5'd8:  e_nf <= qb[19:0];
          5'd9:  e_h6 <= qb;
          5'd10: e_h7 <= qb;
          5'd11: begin e_lvl <= qb[19:0]; e_ph <= qb[21:20]; end
          5'd12: e_q <= qb[19:0];
          5'd13: begin e_tl <= qb[15:0]; st <= S_EA; end
          default: ;
        endcase
      end
      S_EA: begin                           // the loop's span
        e_fore <= e_loop & (e_reps == 8'd0);
        if (e_le == 19'd0) e_le <= e_len;
        e_span <= ((e_le == 19'd0) ? e_len : e_le) - e_ls;
        st <= S_EB;
      end
      S_EB: begin em_a <= {12'd0, e_reps}; em_b <= {1'b0, e_span}; st <= S_EC; end
      S_EC: begin em_a <= {12'd0, e_reps - e_left}; em_b <= {1'b0, e_span}; st <= S_ED; end
      S_ED: begin                           // the effect's length, and how far in
        e_tot <= ~e_loop ? {9'd0, e_len} : e_fore ? {9'd0, e_le} : {9'd0, e_len} + em_p[27:0];
        st <= S_EE;
      end
      S_EE: begin
        e_done <= (e_loop & ~e_fore) ? {8'd0, e_nf} + em_p[27:0] : {8'd0, e_nf};
        st <= S_EG;
      end
      S_EF: st <= S_EG;
      S_EG: begin
        e_rem <= {1'b0, e_done};
        e_dc  <= 4'd0;
        if (e_done >= e_tot) begin e_tau <= 16'hFFFF; st <= S_EI; end
        else st <= S_EH;
      end
      S_EH: begin                           // tau = (done << 16) / total, a bit a clock
        if ({e_rem[27:0], 1'b0} >= {1'b0, e_tot}) begin
          e_rem <= {e_rem[27:0], 1'b0} - {1'b0, e_tot};
          e_tau <= {e_tau[14:0], 1'b1};
        end else begin
          e_rem <= {e_rem[27:0], 1'b0};
          e_tau <= {e_tau[14:0], 1'b0};
        end
        e_dc <= e_dc + 4'd1;
        if (e_dc == 4'd15) st <= S_EI;
      end
      S_EI: begin
        e_dw  <= e_tau - e_tl;
        e_rel <= relq[ev];
        e_rclr <= 16'd1 << ev;
        st <= S_EJ;
      end
      S_EJ: begin                           // issue the volume stage's step,
        e_ph2 <= e_pha;
        ei_r  <= 7'd127 - e_code;
        ei_d  <= (e_pha == 2'd3) ? 16'd1 : e_d;
        st <= S_EJ1;
      end
      S_EJ1: begin                          // the release ramp's,
        ei_r <= 7'd127 - e_h6[6:0];
        ei_d <= 16'hFFFF - e_tau;
        st <= S_EJ2;
      end
      S_EJ2: begin                          // and the sweep's
        ei_r <= 7'd127 - e_h7[29:23];
        ei_d <= e_pm[1] ? e_dw : 16'd1;
        st <= S_EK;
      end
      S_EK: begin
        if (e_vm != 2'd0) begin
          case (e_ph2)
            2'd0: if (e_nl >= {1'b0, EFULL}) begin e_lvl <= EFULL; e_ph <= 2'd1; end
                  else begin e_lvl <= e_nl[19:0]; e_ph <= 2'd0; end
            2'd1: if (e_lvl - e_sl <= einc[19:0] || einc[20]) begin e_lvl <= e_sl; e_ph <= 2'd2; end
                  else begin e_lvl <= e_lvl - einc[19:0]; e_ph <= 2'd1; end
            2'd2: e_ph <= 2'd2;
            default: if ({1'b0, e_lvl} <= einc) begin e_lvl <= 20'd0; e_ph <= 2'd3; active[ev] <= 1'b0; end
                     else begin e_lvl <= e_lvl - einc[19:0]; e_ph <= 2'd3; end
          endcase
        end
        st <= S_ER0;
      end
      S_ER0: begin e_ramp <= einc; st <= S_ER1; end
      S_ER1: begin
        e_pinc <= einc;
        em_a <= e_lvl;
        em_b <= (e_ramp > {1'b0, EFULL}) ? EFULL : e_ramp[19:0];
        st <= S_ER2;
      end
      S_ER2: st <= S_ER3;
      S_ER3: begin
        e_e <= (e_vm == 2'd0) ? 10'd512 : (e_vm[1] & ~e_fore) ? em_p[38:29] : e_lvl[19:10];
        st <= S_EG0;
      end
      S_EG0: begin em_a <= {11'd0, e_w4[8:0]};  em_b <= {10'd0, e_e}; st <= S_EG1; end
      S_EG1: begin em_a <= {11'd0, e_w4[17:9]}; em_b <= {10'd0, e_e}; st <= S_EG2; end
      S_EG2: begin e_gle <= em_p[17:9]; st <= S_EG3; end
      S_EG3: begin e_gre <= em_p[17:9]; st <= S_EP0; end
      S_EP0: st <= S_EP1;                   // the sweep
      S_EP1: begin
        if (e_pm != 2'd0) e_q <= (e_nq > {1'b0, EFULL}) ? EFULL : e_nq[19:0];
        st <= S_EP2;
      end
      S_EP2: begin
        em_a  <= {11'd0, e_dif[8] ? (9'd0 - e_dif) : e_dif};
        em_b  <= (e_q == EFULL) ? 20'd256 : {12'd0, e_q[18:11]};
        e_neg <= e_dif[8];
        st <= S_EP3;
      end
      S_EP3: st <= S_EP4;
      S_EP4: begin e_idx <= e_x0[13:6]; e_oct <= e_x0[16:14]; st <= S_EP5; end
      S_EP5: st <= S_EP6;                   // the table
      S_EP6: begin
        em_a <= {2'd0, e_w3[17:0]};
        em_b <= {4'd0, e_exq >> (3'd5 - e_oct)};
        st <= S_EP7;
      end
      S_EP7: st <= S_EP8;
      S_EP8: begin
        e_w21 <= (e_pm == 2'd0) ? e_w3 : {2'd0, (e_stv > 20'h3FFFF) ? 18'h3FFFF : e_stv[17:0]};
        e_w22 <= (e_vm == 2'd0) ? e_w4 : {e_gre, e_gle};
        ek <= 5'd0;
        st <= S_ES;
      end
      S_ES: begin                           // five words back
        ek <= ek + 5'd1;
        if (ek == 5'd4) st <= S_EN;
      end
      S_EN: begin
        ej <= ej + 2'd1;
        st <= (ej == 2'd3) ? S_FX0 : S_E0;
      end

      // the effects (rev 0.49): they add their outputs into mixl / mixr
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

  // ---- the handles and the play machine (rev 0.41) -----------------------
  reg [31:0] htab [0:2047];                // {handle, word}: 8 words a handle
  reg  [7:0] th = 8'd0;                    // the write pointer: handle, word
  reg  [2:0] tw = 3'd0;
  reg  [7:0] td0 = 8'd0, td1 = 8'd0, td2 = 8'd0;
  reg [10:0] h_ra;
  reg [31:0] hq;
  always @(posedge clk) begin
    if (tg_wr && addr_q[3:0] == 4'hD) htab[{th, tw}] <= {din, td2, td1, td0};
    hq <= htab[h_ra];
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
  reg [15:0] s_rat = 16'd0;                //   ratio,
  reg  [3:0] s_v = 4'd0;                   //   the voice asked for
  reg        s_pend = 1'b0;                //   waiting for the play machine
  reg  [7:0] s_last = 8'd0;                //   $00 made, $FF ignored
  reg        t_st = 1'b0;                  // the machine is steering, not playing
  reg  [7:0] dropped = 8'd0, tg_last = 8'hFF;
  (* ramstyle = "logic" *) reg [7:0] vh [0:15];   // 16 bytes: registers, not an M9K
  reg  [3:0] vh_sel = 4'd0;
  wire [7:0] vh_q = vh[vh_sel];
  reg [15:0] vhv = 16'd0;                  // voices whose vh is a play's (a 65816 key-on forgets it)
  reg [15:0] t_match;                      // the voices a stop of handle din would key off
  integer mj;
  always @* for (mj = 0; mj < 16; mj = mj + 1) t_match[mj] = vhv[mj] & (vh[mj] == din);
  integer vi;
  initial for (vi = 0; vi < 16; vi = vi + 1) vh[vi] = 8'd0;

  localparam T_IDLE = 3'd0, T_RD = 3'd1, T_PICK = 3'd2, T_GAIN = 3'd3, T_WR = 3'd4;
  reg  [2:0] tst = T_IDLE;
  reg  [7:0] th_p;                         // the handle being played
  reg  [3:0] tk;
  reg [31:0] h0, h1, h2, h3, h4, h5, h6, h7;
  reg        u_vol, u_pan, u_pit, u_snd;   // this play's overrides
  reg  [8:0] u_volv;
  reg  [7:0] u_panv;
  reg [15:0] u_pitv;
  reg  [7:0] u_sndv;
  reg [17:0] t_step;                       // the step, the override's ratio on it
  reg  [3:0] tv;
  reg  [8:0] g_l, g_r;
  wire [15:0] t_busy = active | pend_on;
  wire [15:0] t_free = ~t_busy & 16'hFFF8;
  reg  [4:0] t_pick;                       // the lowest free voice; bit 4: none
  integer pj;
  always @* begin
    t_pick = 5'h10;
    for (pj = 15; pj >= 0; pj = pj - 1) if (t_free[pj]) t_pick = pj[4:0];
  end
  wire [8:0] t_vol = u_vol ? u_volv : h2[28:20];
  wire signed [7:0] t_pan = u_pan ? u_panv : h3[27:20];
  wire [6:0] t_k = t_pan[7] ? (7'd0 + t_pan[6:0]) : (7'd0 - t_pan[6:0]);   // 128 + pan, 128 - pan
  wire [15:0] t_far = t_vol * t_k;
  wire [33:0] t_prod = h3[17:0] * u_pitv;
  wire [31:0] t_w3 = u_pit ? {14'd0, t_step} : {12'd0, h3[19:0]};
  wire [31:0] t_w4 = {7'd0, g_r, 7'd0, g_l};

  // what goes to port A this clock
  always @* begin
    case (tk)
      4'd0: tg_wd = {2'd0, h0[29], 2'd0, h0[26], 1'b0, h0[24], 5'd0, h0[18:0]};
      4'd1: tg_wd = {13'd0, h1[18:0]};
      4'd2: tg_wd = {13'd0, h4[18:0]};     // the loop start
      4'd3: tg_wd = t_w3;
      4'd4: tg_wd = t_w4;
      4'd5: tg_wd = {19'd0, h1[31:19]};
      4'd6: tg_wd = {h4[31:24], 5'd0, h5[18:0]};   // repeats, the loop end
      4'd7: tg_wd = {24'd0, u_snd ? u_sndv : h2[7:0]};   // the sends (rev 0.49)
      4'd8: tg_wd = h6;                    // W16, W17: the envelopes (rev 0.46)
      4'd9: tg_wd = h7;
      4'd13: tg_wd = t_w3;                 // W21: the step the pass takes
      4'd14: tg_wd = (h6[31:30] != 2'd0) ? 32'd0 : t_w4;   // W22: its gains
      default: tg_wd = 32'd0;              // W18-W20 (the state), W23
    endcase
    tg_va = {tv, tk[3], 1'b0, tk[2:0]};
    tg_we = (tst == T_WR);
    h_ra  = {th_p, tk[2:0]};
  end

  always @(posedge clk) begin
    tg_key <= 16'd0;                       // one clock: the masks block takes it
    tg_off <= 16'd0;
    if (reg_wr && addr_q[3:0] == 4'h6) begin   // the 65816's own key-on
      vhv  <= vhv & ~{din, lat_on};
      envv <= envv & ~{din, lat_on};
      venv <= venv & ~{din, lat_on};
    end
    begin : relq_b                         // releases: asked by a stop, served by the engine
      reg [15:0] r;
      r = relq & ~e_rclr;
      if (reg_wr && addr_q[3:0] == 4'h6) r = r & ~{din, lat_on};
      if (tst == T_WR && ~we_a && tk == 4'd15) r = r & ~(16'd1 << tv);
      if (tg_wr && addr_q[3:0] == 4'h4) r = r | (t_match & venv);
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
        4'hF: begin s_v <= din[3:0]; s_pend <= 1'b1; end
        default: ;
      endcase
    end
    if (tg_wr) begin
      case (addr_q[3:0])
        4'h0: if (tst != T_IDLE && dropped != 8'hFF) dropped <= dropped + 8'd1;   // busy: lost
        4'h1: volo[7:0] <= din;
        4'h2: begin volo[8] <= din[0]; volo_on <= 1'b1; end
        4'h3: begin pano <= din; pano_on <= 1'b1; end
        4'h4: tg_off <= t_match & ~venv;   // stop by handle (an envelope's: its release)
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

    case (tst)
      T_IDLE: if (tg_wr && addr_q[3:0] == 4'h0) begin
        th_p <= din;
        u_vol <= volo_on; u_volv <= volo; u_pan <= pano_on; u_panv <= pano;
        u_pit <= pito_on; u_pitv <= pito;
        u_snd <= sndo_on; u_sndv <= sndo;
        volo_on <= 1'b0; pano_on <= 1'b0; pito_on <= 1'b0; sndo_on <= 1'b0;
        tk  <= 4'd0;
        tst <= T_RD;
      end else if (s_pend && ~(fx_wr && addr_q[3:0] == 4'hF)) begin   // a steer (rev 0.50)
        s_pend <= 1'b0;
        if (vhv[s_v] && vh[s_v] == s_h) begin
          th_p <= s_h;
          tv   <= s_v;
          u_vol <= 1'b1; u_volv <= s_vol; u_pan <= 1'b1; u_panv <= s_pan;
          u_pit <= 1'b1; u_pitv <= s_rat;
          t_st <= 1'b1;
          s_last <= 8'h00;
          tk  <= 4'd0;
          tst <= T_RD;
        end else s_last <= 8'hFF;
      end
      T_RD: begin                          // a word asked for each clock; each lands the next
        tk <= tk + 4'd1;
        case (tk)
          4'd1: h0 <= hq;
          4'd2: h1 <= hq;
          4'd3: h2 <= hq;
          4'd4: h3 <= hq;
          4'd5: h4 <= hq;
          4'd6: h5 <= hq;
          4'd7: h6 <= hq;
          4'd8: begin h7 <= hq; tst <= T_PICK; end
          default: ;
        endcase
      end
      T_PICK: begin
        if (t_st) tst <= T_GAIN;           // a steer has its voice
        else if (t_pick[4]) begin
          if (dropped != 8'hFF) dropped <= dropped + 8'd1;   // none free
          tg_last <= 8'hFF;
          tst <= T_IDLE;
        end else begin
          tv  <= t_pick[3:0];
          tst <= T_GAIN;
        end
      end
      T_GAIN: begin
        g_l <= (~t_pan[7] & (t_pan != 8'sd0)) ? t_far[15:7] : t_vol;
        g_r <= t_pan[7] ? t_far[15:7] : t_vol;
        t_step <= (t_prod[33:32] != 2'd0) ? 18'h3FFFF : t_prod[31:14];
        tk  <= t_st ? 4'd3 : 4'd0;         // a steer writes W3 and W4 only
        tst <= T_WR;
      end
      T_WR: if (~we_a) begin               // a 65816 write this clock goes first
        tk <= tk + 4'd1;
        if (t_st) begin
          if (tk == 4'd4) begin t_st <= 1'b0; tst <= T_IDLE; end
        end else if (tk == 4'd15) begin
          tg_key  <= 16'd1 << tv;
          vh[tv]  <= th_p;
          vhv[tv] <= 1'b1;
          envv[tv] <= (h6[31:30] != 2'd0) | (h7[31:30] != 2'd0);
          venv[tv] <= (h6[31:30] != 2'd0);
          tg_last <= {4'd0, tv};
          tst <= T_IDLE;
        end
      end
      default: tst <= T_IDLE;
    endcase
  end

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (pg_t)
    case (addr_q[3:0])
      4'h0: dout = tg_last;
      4'h7: dout = dropped;
      4'hF: dout = vh_q;
      default: dout = 8'h00;
    endcase
    else if (pg_f && addr_q[3:0] == 4'hF) dout = s_last;   // steering (rev 0.50)
    else if (pg_s)
    case (addr_q[3:0])
      4'h0: dout = wr0[7:0];
      4'h1: dout = wr0[15:8];
      4'h2: dout = {4'd0, wr0[19:16]};
      4'h3: dout = rd0[7:0];
      4'h4: dout = rd0[15:8];
      4'h5: dout = {4'd0, rd0[19:16]};
      4'h6: dout = und0;
      4'h8: dout = wr1[7:0];
      4'h9: dout = wr1[15:8];
      4'hA: dout = {4'd0, wr1[19:16]};
      4'hB: dout = rd1[7:0];
      4'hC: dout = rd1[15:8];
      4'hD: dout = {4'd0, rd1[19:16]};
      4'hE: dout = und1;
      default: dout = 8'h00;
    endcase
    else
    case (addr_q[3:0])
      4'h0: dout = r_va;
      4'h1: dout = qa[7:0];
      4'h2: dout = qa[15:8];
      4'h3: dout = qa[23:16];
      4'h4: dout = qa[31:24];
      4'h5: dout = active[7:0] | pend_on[7:0];      // with the key-ons not applied yet
      4'h6: dout = active[15:8] | pend_on[15:8];
      4'h9: dout = {6'd0, (st != S_IDLE), r_en};
      4'hA: dout = r_mtgt[7:0];
      4'hB: dout = {7'd0, r_mtgt[8]};
      4'hC: dout = overruns;
      4'hD: dout = pass_len[7:0];
      4'hE: dout = pass_len[15:8];
      4'hF: dout = passes;
      default: dout = 8'h00;
    endcase
  end

endmodule
