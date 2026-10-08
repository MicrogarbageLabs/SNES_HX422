`timescale 1 ns / 1 ns
// ============================================================
//  hx_dac.v -- the DAC output stage, lean-audio edition (G2).
//
//  From main's T7 stage (8a6c1c5 + the boot quiet of 451298f), with
//  everything a lean core does not need taken out: the test tone, its
//  registers, and all four of its multipliers. The fade-in it used to do
//  with two of them is now the mixer's master ramp, through the mixer's own
//  multiplier, so this stage is shifts and registers only.
//
//  The serial side follows stock sd2snes's dac.v, which is what the board's
//  DAC expects: from the 96 MHz clock, MCLK = clk/8, LRCK = clk/512
//  (187.5 kHz), SCLK = clk/16, 16 bits per channel shifted out most
//  significant bit first and reloaded on each LRCK edge.
//
//  sample_req pulses once per 2,048 clocks (46.875 kHz): the mixer's frame
//  tick. Between two mixer frames the DAC sends four, interpolated in a
//  straight line by quarter steps -- shifts, no multiplier. The mixer frame
//  is one frame behind so both endpoints are known.
//
//  Quiet until mix_en first rises: the DAC clicks when its clocks start,
//  and at FPGA configuration that would land in the middle of the menu.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_dac (
  input             clk,           // CLK2, 96 MHz

  output            sample_req,    // one pulse per mixer frame, 46.875 kHz
  input             mix_en,
  input  signed [15:0] mix_l,
  input  signed [15:0] mix_r,

  output            mclk_out,
  output            lrck_out,
  output            sclk_out,
  output            sdout
);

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

  reg audio_live = 1'b0;
  always @(posedge clk) if (mix_en) audio_live <= 1'b1;

  assign mclk_out = audio_live ? ~mclk_sreg[2] : 1'b0;
  assign lrck_out = audio_live ?  lrck_sreg[2] : 1'b0;
  assign sclk_out = audio_live ?  sclk_sreg[1] : 1'b0;

  // ---- 4x straight-line interpolation between mixer frames ----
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
        smpshift <= lrck ? ip_l[15:0] : ip_r[15:0];
      else
        smpshift <= {smpshift[14:0], 1'b0};
    end
  end

endmodule
