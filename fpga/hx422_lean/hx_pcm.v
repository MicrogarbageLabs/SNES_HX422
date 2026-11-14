`timescale 1 ns / 1 ns
// ============================================================
//  hx_pcm.v -- the 3D core's music: one stereo 16-bit stream from a ring on the second bus, at the DAC's
//  rate. It replaces the mixer (hx_mix.v) in the 3D core only (main.v, HX_CORE3D): the voices, the sound
//  records, the effects and the steering are gone, and the overworld's music is made at 46,875 Hz offline
//  (tools/wav-rate.c), so nothing is resampled here: a frame of the ring is a frame out.
//
//  The ring, as the mixer's stream lane 0 keeps it (so the ARM's side is the same): the ARM writes the
//  count of frames it has put in the ring over SPI (mcu_wr_*, lane 0: the write index, in frames), and reads
//  the count of frames played back (rd0: the read index). Frame i is at ring slot (i mod size), 4 bytes:
//  left low, left high, right low, right high. The ring's base and its size are set by the 65816.
//
//  Each frame tick (46,875 Hz, the DAC's sample_req) the output takes the frame fetched after the last tick,
//  and the reader fetches the next, over the second bus's port (mx_*): four byte reads, a few tens of clocks,
//  well inside a frame. A frame not there (the ARM is behind, or the ring is empty) plays as silence and
//  counts as an underrun; the frame is then still the next one, so nothing is skipped. An overrun (the ARM
//  has written more than a ring holds) plays as silence, and the reader waits for the ARM to catch up.
//  Enabled, the reader starts from frame 0.
//
//  Registers (the mixer's addresses where the audio library touches them, so its start-up still runs):
//    $3C99  R/W  bit 0: enabled (the DAC's mix_en). The library's audio start-up sets it.
//    $3C9A  R/W  master volume, 16 bits, 256 = 1.0 (low byte, then high); the library sets 256.
//    $3CA0  W    the write index (3 bytes); the ARM's SPI write is the one that counts, the CPU's is ignored.
//    $3CA3  R    the read index, frames played (3 bytes, low first); $3CA6 R the underruns, saturating.
//    $3CE0  W    the ring's base on the second bus (3 bytes, low first); $3CE3 W the size in frames (3 bytes).
//    Lane 1 (voice lines) and every other mixer register: nothing (reads 0, writes ignored).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_pcm (
  input             clk,           // CLK2, 96 MHz

  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,
  output            reg_hit,
  output reg  [7:0] dout,

  input             tick,          // one pulse per frame: 46,875 Hz
  output            mix_en,
  output reg signed [15:0] out_l = 16'sd0,
  output reg signed [15:0] out_r = 16'sd0,

  output reg        mx_req = 1'b0,
  output     [18:0] mx_addr,
  output            mx_we,
  output      [7:0] mx_wdata,
  input             mx_ack_in,
  input       [7:0] mx_rdata,

  input             mcu_wr_we,
  input             mcu_wr_lane,
  input      [19:0] mcu_wr_val,
  output reg [19:0] rd0 = 20'd0,
  output     [19:0] rd1
);

  // ---- the registers' decode ------------------------------------------------
  wire  [15:0] a = addr_q[15:0];
  wire         r_ctl  = (a == 16'h3C99);
  wire         r_mas  = (a == 16'h3C9A) | (a == 16'h3C9B);
  wire         r_wr   = (a >= 16'h3CA0) & (a <= 16'h3CA2);
  wire         r_rd   = (a >= 16'h3CA3) & (a <= 16'h3CA6);
  wire         r_ln1  = (a >= 16'h3CA8) & (a <= 16'h3CAE);
  wire         r_base = (a >= 16'h3CE0) & (a <= 16'h3CE2);
  wire         r_size = (a >= 16'h3CE3) & (a <= 16'h3CE5);
  assign reg_hit = ~addr_q[22] & (r_ctl | r_mas | r_wr | r_rd | r_ln1 | r_base | r_size);
  assign rd1 = 20'd0;

  // ---- state ----------------------------------------------------------------
  reg        en = 1'b0;
  reg [15:0] mas = 16'd256;
  reg [19:0] wr0 = 20'd0;               // frames the ARM has written (SPI)
  reg [19:0] nf = 20'd0;                // the next frame to deliver (rd0)
  reg [18:0] rp = 19'd0;                // its ring slot
  reg  [7:0] und = 8'd0;
  reg [18:0] rbase = 19'd0, rsize = 19'd0;
  reg        hv = 1'b0;                 // a frame is fetched and waits for the tick
  reg  [1:0] ph = 2'd0;                 // the fetch: 0 idle, 1 a byte's request up, 2 the gap after it
  reg  [1:0] bi = 2'd0;                 // which byte of the frame
  reg  [7:0] b0 = 8'd0, b1 = 8'd0, b2 = 8'd0;
  reg [18:0] fa = 19'd0;                // the fetched frame's ring address
  reg signed [15:0] hl = 16'sd0, hr = 16'sd0;
  assign mix_en = en;

  wire [19:0] gdist = wr0 - nf;         // frames written and not yet delivered
  wire        have  = en & (gdist != 20'd0) & (gdist <= {1'b0, rsize});

  assign mx_we = 1'b0;
  assign mx_wdata = 8'd0;
  assign mx_addr = fa + {17'd0, bi};

  // the gain: a 16-bit sample times the master (256 = 1.0), down by 8 bits, clipped
  wire signed [32:0] pl = $signed({hl[15], hl}) * $signed({1'b0, mas});
  wire signed [32:0] pr = $signed({hr[15], hr}) * $signed({1'b0, mas});
  wire signed [32:0] sl = pl >>> 8;
  wire signed [32:0] sr = pr >>> 8;

  // ---- the read-back: the registers the CPU can read ----------------------------
  always @(posedge clk) begin
    case (a)
      16'h3C99: dout <= {7'd0, en};
      16'h3C9A: dout <= mas[7:0];
      16'h3C9B: dout <= mas[15:8];
      16'h3CA3: dout <= nf[7:0];
      16'h3CA4: dout <= nf[15:8];
      16'h3CA5: dout <= {4'd0, nf[19:16]};
      16'h3CA6: dout <= und;
      16'h3CE0: dout <= rbase[7:0];
      16'h3CE1: dout <= rbase[15:8];
      16'h3CE2: dout <= {5'd0, rbase[18:16]};
      16'h3CE3: dout <= rsize[7:0];
      16'h3CE4: dout <= rsize[15:8];
      16'h3CE5: dout <= {5'd0, rsize[18:16]};
      default:  dout <= 8'd0;
    endcase
  end

  // ---- the one state block --------------------------------------------------
  always @(posedge clk) begin
    if (wr_end & reg_hit) begin
      if (r_ctl) begin
        if (din[0] & ~en) begin         // enabled: from frame 0, nothing played yet
          nf <= 20'd0; rp <= 19'd0; und <= 8'd0;
        end
        en <= din[0];
      end
      if (a == 16'h3C9A) mas[7:0] <= din;
      if (a == 16'h3C9B) mas[15:8] <= din;
      if (a == 16'h3CE0) rbase[7:0] <= din;
      if (a == 16'h3CE1) rbase[15:8] <= din;
      if (a == 16'h3CE2) rbase[18:16] <= din[2:0];
      if (a == 16'h3CE3) rsize[7:0] <= din;
      if (a == 16'h3CE4) rsize[15:8] <= din;
      if (a == 16'h3CE5) rsize[18:16] <= din[2:0];
    end
    if (mcu_wr_we & ~mcu_wr_lane) wr0 <= mcu_wr_val;
    rd0 <= nf;

    if (!en) begin
      out_l <= 16'sd0; out_r <= 16'sd0;
      hv <= 1'b0; ph <= 2'd0; mx_req <= 1'b0;
    end else begin
      if (tick) begin
        if (hv) begin
          out_l <= sl > 32767 ? 16'sd32767 : sl < -32768 ? -16'sd32768 : sl[15:0];
          out_r <= sr > 32767 ? 16'sd32767 : sr < -32768 ? -16'sd32768 : sr[15:0];
          nf <= nf + 20'd1;
          rp <= (rp + 19'd1 >= rsize) ? 19'd0 : rp + 19'd1;
          hv <= 1'b0;
        end else begin
          out_l <= 16'sd0; out_r <= 16'sd0;
          if (und != 8'hFF) und <= und + 8'd1;
        end
      end else if (ph == 2'd0 & !hv & have) begin
        ph <= 2'd1; bi <= 2'd0; mx_req <= 1'b1;
        fa <= rbase + {rp[16:0], 2'b00};
      end

      if (ph == 2'd1 & mx_ack_in) begin   // a byte has come back: keep it, then drop the request for a clock
        mx_req <= 1'b0;
        case (bi)
          2'd0: b0 <= mx_rdata;
          2'd1: b1 <= mx_rdata;
          2'd2: b2 <= mx_rdata;
          default: ;
        endcase
        if (bi == 2'd3) begin
          hl <= $signed({b1, b0});                     // left: low byte first
          hr <= $signed({mx_rdata, b2});               // right: the byte just back is its high byte
          ph <= 2'd0; hv <= 1'b1;
        end else begin
          bi <= bi + 2'd1; ph <= 2'd2;
        end
      end else if (ph == 2'd2) begin     // the gap: the next byte's request
        mx_req <= 1'b1; ph <= 2'd1;
      end
    end
  end
endmodule
