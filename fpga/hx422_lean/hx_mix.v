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
//
//  Stream lanes (G3), $3CA0-$3CAF, lane 0 at +0, lane 1 at +8:
//    +0/+1  W the write index's low bytes, latched; +2 W bits 19:16, which
//           publishes it. R +0..2 the write index.
//    +3..5  R the read index (where the lane's voice has got to)
//    +6     R underruns (saturating): fetches the guard refused
//    +7     R own-guard underruns (rev 0.40, saturating), every own-guard voice's;
//           W any value clears it
//  The ARM publishes the same write index over SPI (mcu_wr_*), and reads
//  the read index back (rd0/rd1).
//
//  Own-guard stream voices (rev 0.40, PSRAM sound effects): W0 bit 30 with
//  the stream bit. W7 is the voice's own write index (frames written, the
//  head counted), published by the 65816's feeder; the lane is ignored and
//  its rd left alone. d = W7 - i (20 bits): 0, or bit 19 set (the reader is
//  ahead), is an underrun. W2 is the total length: from frame W2 on, silence
//  with no guard, and the voice ends at W2 + 3. A stream voice loads W7 in
//  the step a plain voice loads W15 (streams never loop, so they never use
//  the loop start's decoder state) and doesn't store W15 back.
//
//  Handles (rev 0.41), $3C60-$3C6F: 256 sound records (four words each, in
//  4 M9K) the 65816 writes once; a play is one write of the handle's number.
//  A small machine reads the record, takes the lowest free voice (4-15 for
//  a fed PSRAM sound, 3-15 for a resident one; "free" = not active and not
//  keyed on yet), works out the gains from the volume and pan (the record's
//  defaults, or the overrides written since the last play; the balance law
//  of hx_gains, on one 9 x 7 multiply), writes the voice's words W0-W7
//  through port A (a 65816 write in the same clock wins, and the machine
//  waits), and keys the voice on: about 20 clocks. mix_ref.c has the record
//  layout and the registers. The active mask reads back with the pending
//  key-ons included, so the 65816's own voice search can't take one.
//
//  The feeder (rev 0.42): a play also sets up its voice's feed state (a
//  small RAM, four words a voice); a write to $3C64, made by the 65816 from
//  WRAM in hx_frame_begin, runs a feed pass: for each fed voice still
//  playing, read its place (W9), work out the room in its 4 KB ring, the
//  cap and the bytes left, have the mover (hx_mover.v's job port) copy that
//  much from PSRAM into the ring in one or two pieces, then publish W7.
//  mix_ref.c's feed_pass is the definition.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_mix #(
  parameter ROM_FILE = "hx_mix_rom.hex"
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
  output reg        mx_req = 1'b0,
  output reg [18:0] mx_addr = 19'd0,
  input             mx_ack,
  input       [7:0] mx_rdata,

  // ---- the feeder's jobs for the mover (rev 0.42) ----
  output            j_go,
  output     [23:0] j_src,
  output     [18:0] j_dst,
  output     [15:0] j_len,
  input             mv_busy,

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
  assign reg_hit = ~addr_q[22] & (pg_m | pg_s | pg_t);
  wire   reg_wr  = wr_end & reg_hit & pg_m;
  wire   str_wr  = wr_end & reg_hit & pg_s;
  wire   tg_wr   = wr_end & reg_hit & pg_t;

  // ---- voice RAM: port A the 65816, port B the sequencer -------------------
  reg [31:0] vram [0:255];
  reg  [7:0] r_va = 8'd0;
  reg  [7:0] d0 = 8'd0, d1 = 8'd0, d2 = 8'd0;
  reg [31:0] qa, qb;
  wire       we_a = reg_wr & (addr_q[3:0] == 4'h4);
  reg  [7:0] ab;
  reg        we_b;
  reg [31:0] wd_b;
  integer i;
  initial for (i = 0; i < 256; i = i + 1) vram[i] = 32'd0;

  // port A: the 65816, and the handle machine when the 65816 isn't writing.
  // qa (what the 65816 reads back) only takes reads made at r_va.
  reg        tg_we;
  reg [15:0] tg_key = 16'd0;                // the play machine's key-on, one clock
  reg  [7:0] tg_va;
  reg [31:0] tg_wd;
  reg  [7:0] fd_va;                         // the feeder (rev 0.42): W9 read, W7 write
  reg        fd_rd, fd_we;
  reg [31:0] fd_wd;
  wire       tg_wa = tg_we & ~we_a;
  wire       fd_wa = (fd_rd | fd_we) & ~we_a;
  wire [7:0] pa_addr = tg_wa ? tg_va : fd_wa ? fd_va : r_va;
  reg [31:0] qa_raw;
  reg        qa_mine = 1'b1;
  // one address, one write enable, one datum: Quartus maps a port with two
  // write addresses to logic, not to the block RAM
  wire        pa_we = we_a | tg_wa | (fd_we & ~we_a);
  wire [31:0] pa_wd = we_a ? {din, d2, d1, d0} : tg_wa ? tg_wd : fd_wd;
  always @(posedge clk) begin                       // port A
    if (pa_we) vram[pa_addr] <= pa_wd;
    qa_raw  <= vram[pa_addr];
    qa_mine <= ~(tg_wa | fd_wa);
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
  localparam T_NONE = 3'd0, T_ACC0 = 3'd1, T_ACC = 3'd2, T_ML = 3'd3,
             T_MR = 3'd4, T_OL = 3'd5, T_OR = 3'd6;
  reg signed [17:0] opa, opb;           // set by the sequencer for an issue
  reg         [2:0] tag_i;
  reg signed [17:0] ma, mb;
  reg signed [35:0] mp;
  reg         [2:0] tag1 = T_NONE, tag2 = T_NONE;
  always @(posedge clk) begin
    ma <= opa; mb <= opb; tag1 <= tag_i;
    mp <= ma * mb;     tag2 <= tag1;
  end

  reg signed [31:0] acc;
  reg signed [23:0] mixl, mixr;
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
  reg  [7:0] und0 = 8'd0, und1 = 8'd0, und2 = 8'd0;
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
  reg        w16, st2, loop, stream, lane, ph, is_head, adpcm, own;
  reg [19:0] wrv;                       // an own-guard voice's write index (W7)
  // IMA ADPCM: the decoder (W13 {index, predictor}, W14 {position in the
  // block, block address}) and its copy at the loop start (W12, W15)
  reg signed [15:0] pred, spred;
  reg  [6:0] aidx, sidx;
  reg [12:0] apos, spos;
  reg [18:0] ablk, sblk;
  reg  [3:0] nib;
  reg        und = 1'b0;                 // set only by a refused fetch; X here skips an advance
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
  wire        ended = (~stream & ~loop & (nf >= ({1'b0, len} + 20'd3)))
                    | (own & (nf >= ({1'b0, lstart} + 20'd3)));
  wire        own_end = own & (nf >= {1'b0, lstart});    // W2: past the sound's end
  // streams: the ring, and the guard. rp is the voice's place in the ring:
  // 0 at keyon, +1 per frame read from it, back to 0 at its size, so slot 0
  // holds the first frame after the head (the ARM writes frame i at slot
  // (i - head_len) mod size).
  wire [18:0] ring_addr = rbase + (rp << sh);
  wire [18:0] rp_inc    = rp + 19'd1;
  wire [19:0] gdist  = (own ? wrv : lane ? wr1 : wr0) - nf;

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
  wire        starve = (gdist == 20'd0) | (own ? gdist[19] : (gdist > {1'b0, rsize}));

  localparam S_IDLE = 5'd0,  S_VCHK = 5'd1,  S_LD = 5'd2,   S_PH = 5'd3,
             S_FA = 5'd4,    S_FB = 5'd5,    S_FLO = 5'd6,  S_FHI = 5'd7,
             S_FSH = 5'd8,   S_END = 5'd9,   S_IP0 = 5'd10, S_IP1 = 5'd11,
             S_IP2 = 5'd12,  S_IP3 = 5'd13,  S_IP4 = 5'd14, S_W1 = 5'd15,
             S_W2 = 5'd16,   S_GL = 5'd17,   S_GR = 5'd18,  S_ST = 5'd19,
             S_NEXT = 5'd20, S_M0 = 5'd21,   S_M1 = 5'd22,  S_M2 = 5'd23,
             S_M3 = 5'd24,   S_M4 = 5'd25,   S_M5 = 5'd26,  S_FIX = 5'd27,
             S_AD = 5'd28,   S_AD2 = 5'd29;
  reg  [4:0] st = S_IDLE;
  reg  [8:0] master = 9'd0;

  // which voice word the load sequence asks for at step k
  function [3:0] ld_word(input [3:0] kk);
    case (kk)
      4'd0: ld_word = 4'd0;  4'd1: ld_word = 4'd1;  4'd2: ld_word = 4'd2;
      4'd3: ld_word = 4'd3;  4'd4: ld_word = 4'd4;  4'd5: ld_word = 4'd5;
      4'd6: ld_word = 4'd6;  4'd7: ld_word = 4'd8;  4'd8: ld_word = 4'd9;
      4'd9: ld_word = 4'd10; 4'd10: ld_word = 4'd11; 4'd11: ld_word = 4'd12;
      4'd12: ld_word = 4'd13; 4'd13: ld_word = 4'd14;
      default: ld_word = stream ? 4'd7 : 4'd15;  // (stream is in from step 1)
    endcase
  endfunction

  // ---- port B address, the table address and multiplier issues ------------
  always @* begin
    ab    = {v, 4'd0};
    we_b  = 1'b0;
    wd_b  = 32'd0;
    ra    = frac[15:8];
    opa   = 18'sd0;
    opb   = 18'sd0;
    tag_i = T_NONE;
    case (st)
      S_LD:  ab = {v, ld_word(k)};
      S_ST: begin
        we_b = 1'b1;
        case (k[2:0])
          3'd0: begin ab = {v, 4'd8};  wd_b = {15'd0, ph, frac}; end
          3'd1: begin ab = {v, 4'd9};  wd_b = {12'd0, nf}; end
          3'd2: begin ab = {v, 4'd10}; wd_b = {p1, p0}; end
          3'd3: begin ab = {v, 4'd11}; wd_b = {p3, p2}; end
          3'd4: begin ab = {v, 4'd12}; wd_b = stream ? {13'd0, rp} : {9'd0, sidx, spred}; end
          3'd5: begin ab = {v, 4'd13}; wd_b = {9'd0, aidx, pred}; end
          3'd6: begin ab = {v, 4'd14}; wd_b = {apos, ablk}; end
          default: begin ab = {v, 4'd15}; wd_b = {spos, sblk}; we_b = ~stream; end
        endcase
      end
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
  always @(posedge clk) begin
    case (tag2)
      T_ACC0: acc  <= mp[31:0];
      T_ACC:  acc  <= acc + mp[31:0];
      T_ML:   mixl <= mixl + mp[31:8];
      T_MR:   mixr <= mixr + mp[31:8];
      T_OL:   out_l <= sat16(mp[35:8]);
      T_OR:   out_r <= sat16(mp[35:8]);
      default: ;
    endcase
    if (st == S_IDLE && tick) begin mixl <= 24'sd0; mixr <= 24'sd0; end
  end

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
      off_new = (reg_wr && addr_q[3:0] == 4'h8) ? {din, lat_off} : 16'd0;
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
    if (str_wr && addr_q[3:0] == 4'h7) und2 <= 8'd0;     // a write clears the own-guard count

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
                      stream <= qb[27]; lane <= qb[28]; adpcm <= qb[29];
                      own <= qb[27] & qb[30]; end
          4'd2: len    <= qb[18:0];
          4'd3: lstart <= qb[18:0];
          4'd4: step   <= qb[19:0];
          4'd5: begin gl <= qb[8:0]; gr <= qb[24:16]; end
          4'd6: rbase  <= qb[18:0];
          4'd7: rsize  <= qb[18:0];
          4'd8: begin frac <= qb[15:0]; ph <= qb[16]; end
          4'd9: nf     <= qb[19:0];
          4'd10: begin p0 <= qb[15:0]; p1 <= qb[31:16]; end
          4'd11: begin p2 <= qb[15:0]; p3 <= qb[31:16]; end
          4'd12: begin rp <= qb[18:0]; spred <= qb[15:0]; sidx <= qb[22:16]; end
          4'd13: begin pred <= qb[15:0]; aidx <= qb[22:16]; end
          4'd14: begin ablk <= qb[18:0]; apos <= qb[31:19]; end
          4'd15: begin
                   if (stream) wrv <= qb[19:0];
                   else begin sblk <= qb[18:0]; spos <= qb[31:19]; end
                   st <= S_PH;
                 end
          default: ;
        endcase
      end

      S_PH: begin
        if (kon) begin
          active[v] <= 1'b1;
          frac <= 16'd0; nf <= 20'd0; ph <= 1'b0; rp <= 19'd0;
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
        end else if (loop & past_end) begin
          nf <= {1'b0, lstart};
          if (adpcm) begin                  // back to the loop start's decoder state
            pred <= spred; aidx <= sidx; apos <= spos; ablk <= sblk;
          end
        end
        st <= S_FB;
      end

      S_FB: begin
        if (stream & ~is_head) begin
          if (own_end) begin                // past the end: silence, and on to the end
            p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
            st <= S_FSH;
          end else if (starve) begin        // the guard: silence, and hold the place
            p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
            und <= 1'b1;
            if (own) begin if (und2 != 8'hFF) und2 <= und2 + 8'd1; end
            else if (lane) begin if (und1 != 8'hFF) und1 <= und1 + 8'd1; end
            else      begin if (und0 != 8'hFF) und0 <= und0 + 8'd1; end
            st <= S_FSH;
          end else begin
            mx_addr <= ring_addr;
            mx_req  <= 1'b1;
            st      <= S_FLO;
          end
        end else if (~stream & past_end) begin
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
          st <= S_FSH;
        end else begin
          if (adpcm & loop & (nf == {1'b0, lstart})) begin   // remember the loop start
            spred <= pred; sidx <= aidx; spos <= apos; sblk <= ablk;
          end
          mx_addr <= ~adpcm ? fetch_addr
                   : a_hdr  ? ablk
                   : ablk + 19'd4 + {7'd0, a_j[12:1]};
          mx_req  <= 1'b1;
          st      <= S_FLO;
        end
      end

      S_FLO: if (mx_ack) begin
        if (two_b) begin
          lo      <= mx_rdata;
          mx_addr <= mx_addr + 19'd1;
          st      <= S_FHI;
        end else if (adpcm) begin           // a byte of nibbles, low one first
          mx_req <= 1'b0;
          nib    <= a_j[0] ? mx_rdata[7:4] : mx_rdata[3:0];
          st     <= S_AD;
        end else begin                      // 8-bit: unsigned, as WAV stores it
          mx_req <= 1'b0;
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata ^ 8'h80, 8'd0};
          st <= S_FSH;
        end
      end

      S_FHI: if (mx_ack) begin
        if (adpcm) begin                    // a block header: predictor, then index
          pred    <= {mx_rdata, lo};
          mx_addr <= mx_addr + 19'd1;
          st      <= S_FIX;
        end else begin
          mx_req <= 1'b0;
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata, lo};
          st <= S_FSH;
        end
      end

      S_FIX: if (mx_ack) begin              // the header's step index, clamped
        mx_req <= 1'b0;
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
        if (stream & ~is_head & ~und & ~own_end) rp <= (rp_inc == rsize) ? 19'd0 : rp_inc;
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
      S_IP1: st <= S_IP2;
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
          if (stream & ~own) begin if (lane) rd1 <= nf; else rd0 <= nf; end
        end
      end

      S_NEXT: begin
        v  <= v + 4'd1;
        st <= (v == 4'd15) ? S_M0 : S_VCHK;
      end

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

  // ---- the handles, the play machine (rev 0.41) and the feeder (rev 0.42) --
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

  // the feed state, four words a voice (voices 4-15):
  //   F0 {ph[26], on[25], fsh[24], src[23:0]}   F1 left[23:0]
  //   F2 {slot[31:20], written[19:0]}           F3 {cap[31:19], head[18:0]}
  // one port, for the play machine and the feeder (never both at once)
  reg [31:0] fram [0:63];
  integer fi;
  initial for (fi = 0; fi < 64; fi = fi + 1) fram[fi] = 32'd0;
  reg  [5:0] f_a;
  reg        f_we;
  reg [31:0] f_wd;
  reg [31:0] fq;
  always @(posedge clk) begin
    if (f_we) fram[f_a] <= f_wd;
    fq <= fram[f_a];
  end
  reg [15:0] fon = 16'd0;                  // feeding on, by voice (mirrors F0's on)
  reg [15:0] fstop = 16'd0;                // stop bits: the 65816's hx_voice_stop

  reg  [8:0] volo = 9'd0;
  reg  [7:0] pano = 8'd0;
  reg        volo_on = 1'b0, pano_on = 1'b0;
  reg  [7:0] dropped = 8'd0, tg_last = 8'hFF;
  (* ramstyle = "logic" *) reg [7:0] vh [0:15];   // 16 bytes: registers, not an M9K
  reg  [3:0] vh_sel = 4'd0;
  wire [7:0] vh_q = vh[vh_sel];

  localparam T_IDLE = 3'd0, T_RD = 3'd1, T_PICK = 3'd2, T_GAIN = 3'd3, T_WR = 3'd4;
  reg  [2:0] tst = T_IDLE;
  reg  [7:0] th_p;                         // the handle being played
  reg  [3:0] tk;
  reg [31:0] h0, h1, h2, h3, h4, h5, h6;
  reg        u_vol, u_pan;                 // this play's overrides
  reg  [8:0] u_volv;
  reg  [7:0] u_panv;
  reg  [3:0] tv;
  reg  [8:0] g_l, g_r;
  wire       t_fed = h0[31];
  wire [15:0] t_busy = active | pend_on;
  wire [15:0] t_free = ~t_busy & (t_fed ? 16'hFFF0 : 16'hFFF8);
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
  wire [18:0] t_ring = {(7'h2D + {3'd0, tv} - 7'd4), 12'h000};
  integer vi;
  initial for (vi = 0; vi < 16; vi = vi + 1) vh[vi] = 8'd0;

  // ---- the feeder's state ----
  localparam F_IDLE = 4'd0, F_LD = 4'd1, F_CHK = 4'd2, F_NF = 4'd3, F_NF2 = 4'd4,
             F_C1 = 4'd5, F_C2 = 4'd6, F_J1 = 4'd7, F_JW = 4'd8, F_JW2 = 4'd9,
             F_UPD = 4'd10, F_W7 = 4'd11, F_NEXT = 4'd12, F_C3 = 4'd13, F_C4 = 4'd14,
             F_C5 = 4'd15;
  reg  [3:0] fst = F_IDLE;
  reg  [3:0] fv;                           // the voice being fed
  reg  [2:0] fk;
  reg        e_on, e_ph, e_fsh;
  reg [23:0] e_src, e_left;
  reg [19:0] e_wr, e_nf;
  reg [11:0] e_slot;
  reg [18:0] e_head;
  reg [12:0] e_cap;
  reg [12:0] e_n, e_p1;                    // this voice's bytes, and the first piece
  reg        e_two;                        // the second piece is still to go
  reg [15:0] fbytes = 16'd0, fed_last = 16'd0;
  reg [20:0] e_used;
  reg [12:0] e_roomr, e_mr;                // the sum, a step a clock (timing)
  wire [19:0] e_rs   = (e_ph | (e_nf >= {1'b0, e_head})) ? e_nf : {1'b0, e_head};
  wire [20:0] e_ub   = e_fsh ? {e_used[19:0], 1'b0} : e_used;
  wire [12:0] e_room = (e_ub >= 21'd4096) ? 13'd0 : ((13'd4096 - e_ub[12:0]) & 13'h1FFE);
  wire [12:0] e_m    = (e_roomr < e_cap) ? e_roomr : e_cap;
  wire [12:0] e_nn   = (e_left < {11'd0, e_mr}) ? ((e_left[12:0] + 13'd1) & 13'h1FFE) : e_mr;
  wire [12:0] e_toend = 13'd4096 - {1'b0, e_slot};
  wire [18:0] e_ring = {(7'h2D + {3'd0, fv} - 7'd4), 12'h000};
  reg        j_go_r;
  reg [23:0] j_src_r;
  reg [18:0] j_dst_r;
  reg [15:0] j_len_r;
  assign j_go  = j_go_r;
  assign j_src = j_src_r;
  assign j_dst = j_dst_r;
  assign j_len = j_len_r;

  // what goes to port A and to the feed RAM this clock
  always @* begin
    case (tk)
      4'd0: tg_wd = t_fed ? {1'b0, 1'b1, h0[29], 1'b0, 1'b1, 2'd0, h0[24], 5'd0, h0[18:0]}
                          : {2'd0, h0[29], 4'd0, h0[24], 5'd0, h0[18:0]};
      4'd1: tg_wd = {13'd0, h1[18:0]};
      4'd2: tg_wd = t_fed ? {12'd0, h2[19:0]} : 32'd0;
      4'd3: tg_wd = {12'd0, h3[19:0]};
      4'd4: tg_wd = {7'd0, g_r, 7'd0, g_l};
      4'd5: tg_wd = t_fed ? {13'd0, t_ring} : {19'd0, h1[31:19]};
      4'd6: tg_wd = t_fed ? (h0[24] ? 32'd2048 : 32'd4096) : 32'd0;
      4'd7: tg_wd = t_fed ? {13'd0, h1[18:0]} : 32'd0;
      default: tg_wd = 32'd0;              // W9: i = 0 (a feed pass must not see the last sound's)
    endcase
    tg_va = {tv, (tk == 4'd8) ? 4'd9 : tk};
    tg_we = (tst == T_WR);
    h_ra  = {th_p, tk[2:0]};

    // port A for the feeder: W9 read, W7 write
    fd_va = {fv, (fst == F_W7) ? 4'd7 : 4'd9};
    fd_rd = (fst == F_NF);
    fd_we = (fst == F_W7);
    fd_wd = {12'd0, e_wr};

    // the feed RAM: the play machine writes a new voice's state, the feeder
    // reads and writes back
    f_we = 1'b0;
    f_wd = 32'd0;
    f_a  = {fv, fk[1:0]};
    if (tst == T_WR) begin
      f_a  = {tv, tk[1:0]};
      f_we = t_fed & ~we_a & (tk < 4'd4);
      case (tk[1:0])
        2'd0: f_wd = {5'd0, 1'b0, 1'b1, h0[24], h4[23:0]};
        2'd1: f_wd = {8'd0, h5[23:0]};
        2'd2: f_wd = {12'd0, {1'b0, h1[18:0]}};
        default: f_wd = {h6[12:0], h1[18:0]};
      endcase
    end else if (fst == F_UPD) begin
      f_we = 1'b1;
      case (fk[1:0])
        2'd0: f_wd = {5'd0, e_ph, e_on, e_fsh, e_src};
        2'd1: f_wd = {8'd0, e_left};
        default: f_wd = {e_slot, e_wr};
      endcase
    end
  end

  always @(posedge clk) begin
    j_go_r <= 1'b0;
    tg_key <= 16'd0;                       // one clock: the masks block takes it
    if (tg_wr) begin
      case (addr_q[3:0])
        4'h0: if ((tst != T_IDLE || fst != F_IDLE) && dropped != 8'hFF) dropped <= dropped + 8'd1;   // busy: lost
        4'h1: volo[7:0] <= din;
        4'h2: begin volo[8] <= din[0]; volo_on <= 1'b1; end
        4'h3: begin pano <= din; pano_on <= 1'b1; end
        4'h5: fstop[7:0]  <= fstop[7:0]  | din;
        4'h6: fstop[15:8] <= fstop[15:8] | din;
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

    // ---- a play ----
    case (tst)
      T_IDLE: if (tg_wr && addr_q[3:0] == 4'h0 && fst == F_IDLE) begin
        th_p <= din;
        u_vol <= volo_on; u_volv <= volo; u_pan <= pano_on; u_panv <= pano;
        volo_on <= 1'b0; pano_on <= 1'b0;
        tk  <= 4'd0;
        tst <= T_RD;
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
          4'd7: begin h6 <= hq; tst <= T_PICK; end
          default: ;
        endcase
      end
      T_PICK: begin
        if (t_pick[4]) begin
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
        tk  <= 4'd0;
        tst <= T_WR;
      end
      T_WR: if (~we_a) begin               // a 65816 write this clock goes first
        tk <= tk + 4'd1;
        if (tk == 4'd8) begin
          tg_key  <= 16'd1 << tv;
          fon[tv] <= t_fed;
          fstop[tv] <= 1'b0;
          vh[tv]  <= th_p;
          tg_last <= {4'd0, tv};
          tst <= T_IDLE;
        end
      end
      default: tst <= T_IDLE;
    endcase

    // ---- a feed pass ----
    case (fst)
      F_IDLE: if (tg_wr && addr_q[3:0] == 4'h4 && din[0] && tst == T_IDLE) begin
        fv <= 4'd4; fk <= 3'd0; fbytes <= 16'd0;
        fst <= F_LD;
      end
      F_LD: begin                          // F0-F3, asked for at fk, landing at fk + 1
        fk <= fk + 3'd1;
        case (fk)
          3'd1: begin e_src <= fq[23:0]; e_fsh <= fq[24]; e_on <= fq[25]; e_ph <= fq[26]; end
          3'd2: e_left <= fq[23:0];
          3'd3: begin e_wr <= fq[19:0]; e_slot <= fq[31:20]; end
          3'd4: begin e_head <= fq[18:0]; e_cap <= fq[31:19]; fst <= F_CHK; end
          default: ;
        endcase
      end
      F_CHK: begin
        fk <= 3'd0;
        if (~fon[fv]) fst <= F_NEXT;       // (fon, not F0: a voice never fed has no F0)
        else if (fstop[fv] | ~t_busy[fv]) begin  // stopped, or not playing: feeding off
          e_on <= 1'b0;
          fon[fv] <= 1'b0;
          fstop[fv] <= 1'b0;
          fst <= F_UPD;
        end else fst <= F_NF;
      end
      F_NF:  if (~we_a) fst <= F_NF2;      // W9 asked for (a 65816 write goes first)
      F_NF2: fst <= F_C1;                  // (e_nf takes the word below)
      F_C1: begin                           // the place, then what is in the ring
        if (e_nf >= {1'b0, e_head}) e_ph <= 1'b1;
        e_used <= {1'b0, (e_wr - e_rs)};
        fst <= F_C2;
      end
      F_C2: begin e_roomr <= e_room; fst <= F_C3; end        // the room ...
      F_C3: begin e_mr <= e_m; fst <= F_C4; end              // ... no more than the cap ...
      F_C4: begin e_n <= e_nn; fst <= F_C5; end              // ... nor than is left
      F_C5: begin
        e_p1 <= (e_n < e_toend) ? e_n : e_toend;
        e_two <= (e_n > e_toend);
        if (e_n == 13'd0) fst <= F_UPD;    // nothing to bring (the place may have moved past the head)
        else begin
          j_go_r  <= 1'b1;
          j_src_r <= e_src;
          j_dst_r <= e_ring + {7'd0, e_slot};
          j_len_r <= {3'd0, ((e_n < e_toend) ? e_n : e_toend)};
          fst <= F_JW;
        end
      end
      F_JW:  if (mv_busy) fst <= F_JW2;    // the mover has it ...
      F_JW2: if (~mv_busy) begin            // ... and is done
        if (e_two) begin
          e_two   <= 1'b0;
          j_go_r  <= 1'b1;
          j_src_r <= e_src + {11'd0, e_p1};
          j_dst_r <= e_ring;
          j_len_r <= {3'd0, e_n - e_p1};
          fst <= F_JW;
        end else begin
          e_src  <= e_src + {11'd0, e_n};
          e_slot <= e_slot + e_n[11:0];
          e_left <= (e_left > {11'd0, e_n}) ? (e_left - {11'd0, e_n}) : 24'd0;
          e_wr   <= e_wr + (e_fsh ? {8'd0, e_n[12:1]} : {7'd0, e_n});
          if (e_left <= {11'd0, e_n}) begin e_on <= 1'b0; fon[fv] <= 1'b0; end
          fbytes <= fbytes + {3'd0, e_n};
          fst <= F_W7;
        end
      end
      F_W7: if (~we_a) begin fk <= 3'd0; fst <= F_UPD; end    // W7: the data is in
      F_UPD: begin                         // F0-F2 back
        fk <= fk + 3'd1;
        if (fk == 3'd2) fst <= F_NEXT;
      end
      F_NEXT: begin
        fk <= 3'd0;
        if (fv == 4'd15) begin fed_last <= fbytes; fst <= F_IDLE; end
        else begin fv <= fv + 4'd1; fst <= F_LD; end
      end
      default: fst <= F_IDLE;
    endcase
    if (fst == F_NF2) e_nf <= qa_raw[19:0];
  end

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (pg_t)
    case (addr_q[3:0])
      4'h0: dout = tg_last;
      4'h4: dout = {6'd0, (fon != 16'd0), (fst != F_IDLE)};
      4'h5: dout = fed_last[7:0];
      4'h6: dout = fed_last[15:8];
      4'h7: dout = dropped;
      4'hF: dout = vh_q;
      default: dout = 8'h00;
    endcase
    else if (pg_s)
    case (addr_q[3:0])
      4'h0: dout = wr0[7:0];
      4'h1: dout = wr0[15:8];
      4'h2: dout = {4'd0, wr0[19:16]};
      4'h3: dout = rd0[7:0];
      4'h4: dout = rd0[15:8];
      4'h5: dout = {4'd0, rd0[19:16]};
      4'h6: dout = und0;
      4'h7: dout = und2;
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
