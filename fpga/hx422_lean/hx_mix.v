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
//  | stream<<27 | lane<<28, W1 length (a stream's head length), W2 loop
//  start, W3 step 4.16, W4 gains, W5 ring base, W6 ring size in frames,
//  any size (streams; rev 0.29, it was log2 of a power of two in W5); W8-11
//  and W12 its state (W8 bit 16: past the head; W12 the ring position).
//
//  Stream lanes (G3), $3CA0-$3CAF, lane 0 at +0, lane 1 at +8:
//    +0/+1  W the write index's low bytes, latched; +2 W bits 19:16, which
//           publishes it. R +0..2 the write index.
//    +3..5  R the read index (where the lane's voice has got to)
//    +6     R underruns (saturating): fetches the guard refused
//  The ARM publishes the same write index over SPI (mcu_wr_*), and reads
//  the read index back (rd0/rd1).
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

  // ---- stream lanes: the ARM's side (SPI) ----
  input             mcu_wr_we,
  input             mcu_wr_lane,
  input      [19:0] mcu_wr_val,
  output reg [19:0] rd0 = 20'd0,
  output reg [19:0] rd1 = 20'd0
);

  assign reg_hit = ~addr_q[22] & ((addr_q[15:4] == 12'h3C9) | (addr_q[15:4] == 12'h3CA));
  wire   pg_s    = addr_q[5];                      // $3CAx: the stream lanes
  wire   reg_wr  = wr_end & reg_hit & ~pg_s;
  wire   str_wr  = wr_end & reg_hit &  pg_s;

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

  always @(posedge clk) begin                       // port A
    if (we_a) vram[r_va] <= {din, d2, d1, d0};
    qa <= vram[r_va];
  end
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
  reg        w16, st2, loop, stream, lane, ph, is_head;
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
  reg  [3:0] k;   // load steps 0..12, store steps 0..4
  reg        tz;                        // t == 0: the mirror weights are zero

  wire [4:0] t_sum = {1'b0, step[19:16]};
  wire [16:0] frac_sum = {1'b0, frac} + {1'b0, step[15:0]};
  wire [1:0] sh = {1'b0, w16} + {1'b0, st2};
  wire [18:0] fetch_addr = base + (nf[18:0] << sh);
  wire        past_end = (nf >= {1'b0, len});
  wire        ended = ~stream & ~loop & (nf >= ({1'b0, len} + 20'd3));
  // streams: the ring, and the guard. rp is the voice's place in the ring:
  // 0 at keyon, +1 per frame read from it, back to 0 at its size, so slot 0
  // holds the first frame after the head (the ARM writes frame i at slot
  // (i - head_len) mod size).
  wire [18:0] ring_addr = rbase + (rp << sh);
  wire [18:0] rp_inc    = rp + 19'd1;
  wire [19:0] gdist  = (lane ? wr1 : wr0) - nf;
  wire        starve = (gdist == 20'd0) | (gdist > {1'b0, rsize});

  localparam S_IDLE = 5'd0,  S_VCHK = 5'd1,  S_LD = 5'd2,   S_PH = 5'd3,
             S_FA = 5'd4,    S_FB = 5'd5,    S_FLO = 5'd6,  S_FHI = 5'd7,
             S_FSH = 5'd8,   S_END = 5'd9,   S_IP0 = 5'd10, S_IP1 = 5'd11,
             S_IP2 = 5'd12,  S_IP3 = 5'd13,  S_IP4 = 5'd14, S_W1 = 5'd15,
             S_W2 = 5'd16,   S_GL = 5'd17,   S_GR = 5'd18,  S_ST = 5'd19,
             S_NEXT = 5'd20, S_M0 = 5'd21,   S_M1 = 5'd22,  S_M2 = 5'd23,
             S_M3 = 5'd24,   S_M4 = 5'd25,   S_M5 = 5'd26;
  reg  [4:0] st = S_IDLE;
  reg  [8:0] master = 9'd0;

  // which voice word the load sequence asks for at step k
  function [3:0] ld_word(input [3:0] kk);
    case (kk)
      4'd0: ld_word = 4'd0;  4'd1: ld_word = 4'd1;  4'd2: ld_word = 4'd2;
      4'd3: ld_word = 4'd3;  4'd4: ld_word = 4'd4;  4'd5: ld_word = 4'd5;
      4'd6: ld_word = 4'd6;  4'd7: ld_word = 4'd8;  4'd8: ld_word = 4'd9;
      4'd9: ld_word = 4'd10; 4'd10: ld_word = 4'd11;
      default: ld_word = 4'd12;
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
          default: begin ab = {v, 4'd12}; wd_b = {13'd0, rp}; end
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
      on_new  = (reg_wr && addr_q[3:0] == 4'h6) ? {din, lat_on}  : 16'd0;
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
                      stream <= qb[27]; lane <= qb[28]; end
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
          4'd12: begin rp <= qb[18:0]; st <= S_PH; end
          default: ;
        endcase
      end

      S_PH: begin
        if (kon) begin
          active[v] <= 1'b1;
          frac <= 16'd0; nf <= 20'd0; ph <= 1'b0; rp <= 19'd0;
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
        end else if (loop & past_end) nf <= {1'b0, lstart};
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
            mx_addr <= ring_addr;
            mx_req  <= 1'b1;
            st      <= S_FLO;
          end
        end else if (~stream & past_end) begin
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= 16'sd0;
          st <= S_FSH;
        end else begin
          mx_addr <= fetch_addr;
          mx_req  <= 1'b1;
          st      <= S_FLO;
        end
      end

      S_FLO: if (mx_ack) begin
        if (w16) begin
          lo      <= mx_rdata;
          mx_addr <= mx_addr + 19'd1;
          st      <= S_FHI;
        end else begin
          mx_req <= 1'b0;
          p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata, 8'd0};
          st <= S_FSH;
        end
      end

      S_FHI: if (mx_ack) begin
        mx_req <= 1'b0;
        p0 <= p1; p1 <= p2; p2 <= p3; p3 <= {mx_rdata, lo};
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
        if (k[2:0] == 3'd4) begin
          st <= S_NEXT;
          if (stream) begin if (lane) rd1 <= nf; else rd0 <= nf; end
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

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (pg_s)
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
      4'h5: dout = active[7:0];
      4'h6: dout = active[15:8];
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
