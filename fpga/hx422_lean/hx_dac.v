`timescale 1 ns / 1 ns
// ============================================================
//  hx_dac.v — the DAC output stage and a test tone (T7).
//
//  The serial side follows stock sd2snes's dac.v, which is what the board's
//  DAC expects: from the 96 MHz clock, MCLK = clk/8 (12 MHz), LRCK = clk/512
//  (187.5 kHz) and SCLK = clk/16, with 16 bits per channel shifted out most
//  significant bit first and reloaded on each LRCK edge. Stock upsamples
//  44.1 kHz to that rate through a CIC; a source running natively at
//  187.5 kHz needs none of that.
//
//  sample_req pulses once per frame, at the point where the next pair is
//  needed, so the mixer (T8) can feed this stage instead of the tone.
//
//  Tone registers, $3C20-$3C27 in banks with A22 = 0:
//    +0  control: bit 0 enable, bit 1 waveform (0 square, 1 triangle)
//    +1  volume, 0-255, scales the amplitude
//    +2..3  left phase increment: frequency = inc * 187500 / 65536
//    +4..5  right phase increment; 0 means "same as left"
//    +6  channel enables: bit 0 left, bit 1 right (so stereo wiring shows)
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_dac (
  input             clk,           // CLK2, 96 MHz

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,
  output            dreg_hit,
  output reg  [7:0] dout,

  // ---- the mixer, when it is the source (T8) ----
  output            sample_req,    // one pulse per mixer frame, 46.875 kHz
  input             mix_en,
  input  signed [15:0] mix_l,
  input  signed [15:0] mix_r,

  // ---- to the DAC ----
  output            mclk_out,
  output            lrck_out,
  output            sclk_out,
  output            sdout
);

  // ---- decode: $3C20-$3C2F ----
  assign dreg_hit = ~addr_q[22] & (addr_q[15:4] == 12'h3C2);
  wire [3:0] reg_a = addr_q[3:0];
  wire reg_wr = wr_end & dreg_hit;

  reg [7:0] r_ctrl = 8'h00, r_vol = 8'h40, r_chan = 8'h03;
  reg [15:0] r_inc_l = 16'd154, r_inc_r = 16'd0;   // ~440 Hz
  always @(posedge clk) begin
    if (reg_wr) begin
      case (reg_a)
        4'h0: r_ctrl        <= din;
        4'h1: r_vol         <= din;
        4'h2: r_inc_l[7:0]  <= din;
        4'h3: r_inc_l[15:8] <= din;
        4'h4: r_inc_r[7:0]  <= din;
        4'h5: r_inc_r[15:8] <= din;
        4'h6: r_chan        <= din;
        default: ;
      endcase
    end
  end

  always @* begin
    case (reg_a)
      4'h0:    dout = r_ctrl;
      4'h1:    dout = r_vol;
      4'h2:    dout = r_inc_l[7:0];
      4'h3:    dout = r_inc_l[15:8];
      4'h4:    dout = r_inc_r[7:0];
      4'h5:    dout = r_inc_r[15:8];
      4'h6:    dout = r_chan;
      default: dout = 8'h00;
    endcase
  end

  // ---- clocks, as stock divides them ----
  reg [10:0] cnt = 11'h400;
  wire mclk = cnt[2];
  wire lrck = cnt[8];
  wire sclk = cnt[3];

  reg [2:0] mclk_sreg = 0, lrck_sreg = 0;
  reg [1:0] sclk_sreg = 0;


  wire lrck_rising  = ({lrck_sreg[0], lrck} == 2'b01);
  wire lrck_falling = ({lrck_sreg[0], lrck} == 2'b10);
  wire sclk_falling = ({sclk_sreg[0], sclk} == 2'b10);

  always @(posedge clk) begin
    cnt       <= cnt + 11'd1;
    mclk_sreg <= {mclk_sreg[1:0], mclk};
    lrck_sreg <= {lrck_sreg[1:0], lrck};
    sclk_sreg <= {sclk_sreg[0], sclk};
  end

  // ---- quiet until the game asks for audio, then fade in ----
  //  The DAC clicks when its clocks start, and at FPGA configuration that
  //  lands in the middle of the menu with nobody expecting a sound. So the
  //  serial side is held at a defined idle until audio is first enabled --
  //  once, and it stays enabled after that. The fade then keeps the first
  //  sample from being a step: gain climbs to unity over about 11 ms, which
  //  is far below a note and well above a click.
  reg        audio_live = 1'b0;
  reg  [7:0] fade = 8'd0;
  reg  [4:0] fade_div = 5'd0;
  wire       want_audio = mix_en | r_ctrl[0];
  always @(posedge clk) begin
    if (want_audio) audio_live <= 1'b1;
    if (audio_live & lrck_rising) begin
      if (fade_div == 5'd7) begin
        fade_div <= 5'd0;
        if (fade != 8'hFF) fade <= fade + 8'd1;
      end else fade_div <= fade_div + 5'd1;
    end
  end

  assign mclk_out = audio_live ? ~mclk_sreg[2] : 1'b0;
  assign lrck_out = audio_live ?  lrck_sreg[2] : 1'b0;
  assign sclk_out = audio_live ?  sclk_sreg[1] : 1'b0;

  // ---- the tone: one phase accumulator per channel, stepped per frame ----
  reg [15:0] phase_l = 0, phase_r = 0;
  wire [15:0] inc_r_eff = (r_inc_r == 16'd0) ? r_inc_l : r_inc_r;

  // square from the top bit; triangle by folding the top two bits
  function signed [15:0] wave(input [15:0] phase, input is_tri);   // 'tri' is a keyword
    reg [15:0] mag;
    begin
      if (!is_tri) begin
        wave = phase[15] ? -16'sd8192 : 16'sd8192;
      end else begin
        mag  = phase[14] ? (16'd16383 - {2'b0, phase[13:0]}) : {2'b0, phase[13:0]};
        wave = phase[15] ? -$signed(mag) : $signed(mag);
      end
    end
  endfunction

  wire signed [15:0] raw_l = wave(phase_l, r_ctrl[1]);
  wire signed [15:0] raw_r = wave(phase_r, r_ctrl[1]);

  // volume: a plain 8-bit scale, and silence unless enabled
  wire signed [23:0] scaled_l = raw_l * $signed({1'b0, r_vol});
  wire signed [23:0] scaled_r = raw_r * $signed({1'b0, r_vol});
  wire signed [15:0] tone_l = (r_ctrl[0] & r_chan[0]) ? scaled_l[23:8] : 16'sd0;
  wire signed [15:0] tone_r = (r_ctrl[0] & r_chan[1]) ? scaled_r[23:8] : 16'sd0;

  // ---- the mixer's frame rate, and the step up to the DAC's (T8) ----
  //  The mixer renders at 46.875 kHz, one frame per 2,048 clocks, which is a
  //  quarter of the DAC's frame rate and just above 44.1 kHz, so sources are
  //  barely resampled. Sixteen channels take about 500 of those 2,048 cycles;
  //  at the DAC's own 187.5 kHz they would not have fitted.
  //
  //  Between two mixer frames the DAC sends four, interpolated linearly. That
  //  is what stock's CIC is for, and at 4x from a rate this high a straight
  //  line is enough -- and costs no multiplier, since the quarter steps are
  //  shifts. The mixer frame is one frame behind so both endpoints are known.
  assign sample_req = (cnt == 11'd0);

  reg signed [15:0] ip_a_l = 0, ip_b_l = 0, ip_a_r = 0, ip_b_r = 0;
  always @(posedge clk) begin
    if (sample_req) begin
      ip_a_l <= ip_b_l; ip_b_l <= mix_l;
      ip_a_r <= ip_b_r; ip_b_r <= mix_r;
    end
  end

  wire signed [16:0] ip_d_l = $signed({ip_b_l[15], ip_b_l}) - $signed({ip_a_l[15], ip_a_l});
  wire signed [16:0] ip_d_r = $signed({ip_b_r[15], ip_b_r}) - $signed({ip_a_r[15], ip_a_r});
  wire [1:0] ip_q = cnt[10:9];            // which quarter of the mixer frame

  function signed [16:0] quarter; input signed [16:0] d; input [1:0] q;
    case (q)
      2'd0:    quarter = 17'sd0;
      2'd1:    quarter = d >>> 2;
      2'd2:    quarter = d >>> 1;
      default: quarter = (d >>> 1) + (d >>> 2);
    endcase
  endfunction

  wire signed [16:0] ip_l = $signed({ip_a_l[15], ip_a_l}) + quarter(ip_d_l, ip_q);
  wire signed [16:0] ip_r = $signed({ip_a_r[15], ip_a_r}) + quarter(ip_d_r, ip_q);

  wire signed [15:0] src_l = mix_en ? ip_l[15:0] : tone_l;
  wire signed [15:0] src_r = mix_en ? ip_r[15:0] : tone_r;
  wire signed [23:0] fade_l = src_l * $signed({1'b0, fade});
  wire signed [23:0] fade_r = src_r * $signed({1'b0, fade});
  wire signed [15:0] samp_l = (fade == 8'hFF) ? src_l : fade_l[23:8];
  wire signed [15:0] samp_r = (fade == 8'hFF) ? src_r : fade_r[23:8];

  // one frame per LRCK period: step the phases at its rising edge
  always @(posedge clk) begin
    if (lrck_rising) begin
      phase_l <= phase_l + r_inc_l;
      phase_r <= phase_r + inc_r_eff;
    end
  end

  // ---- the shifter, as stock has it ----
  reg [15:0] smpshift = 0;
  reg        sdout_reg = 0;
  assign sdout = sdout_reg;

  always @(posedge clk) begin
    if (!audio_live) begin
      sdout_reg <= 1'b0;                  // a defined idle, not a stale bit
      smpshift  <= 16'd0;
    end else if (sclk_falling) begin
      sdout_reg <= smpshift[15];
      if (lrck_rising | lrck_falling)
        smpshift <= lrck ? samp_l : samp_r;
      else
        smpshift <= {smpshift[14:0], 1'b0};
    end
  end

endmodule
