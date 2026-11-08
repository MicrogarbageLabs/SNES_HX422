`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_rast.v -- the 3D core's back end, step 3a (docs/3d-core.md): a
//  scene of set-up triangles on the second bus (r3d_ref -tridump's .tri)
//  rastered band by band into on-chip Z and colour, shaded, dithered and
//  encoded into the player's ring, frame after frame. The specification is
//  emu/r3d_back.h (r3b_render), byte for byte; tb/hx_3d_rast_tb.v checks the
//  ring against the model's own records.
//
//  Frame n: parity n & 1 (the scene's own parity is the model's; the core
//  draws the layout of the frame it's on), slot n mod nring. Six bands of
//  32 lines in the SNES's order. A band:
//    - its 32 rows of the sky's light into registers, its RAMs cleared;
//    - pass A: each triangle that draws (the bounds first: one that misses
//      the band costs 4 bytes read), set up (ten products on one
//      multiplier), then a pixel a clock over its bounds in the band;
//    - pass B: the shadow casters the same way, marking;
//    - the 120 tiles encoded into the slot (8 pixels read, 6 bytes written
//      a tile row).
//  Then the scene's CGRAM into the record, and the count.
//
//  The pixel pipeline: stage 1, from the running sums at (x, y): inside
//  (three edge functions, the top-left rule), see-through, the opacity
//  plane, Z (clamped to 1-65535), the material, the two levels (lit and
//  shadowed, each dithered as r3b_level); the band's RAMs read. Stage 2: the
//  Z test (strictly nearer) and the write. Pass B's stage 2: the mark where
//  the surface lies in the caster's depth window. A triangle's pixels never
//  repeat inside the pipeline, and the next triangle's fetch drains it.
//
//  The band's RAMs, addressed {row, x}: Z 8192 x 16, colour 8192 x 10
//  ({material, lit level, shadowed level, plain ground, mark}).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_rast (
  input             clk,
  input             on,
  input      [18:0] base,          // the ring
  input       [7:0] nring,
  input      [15:0] used,
  input       [7:0] scene_hi,      // the scene at scene_hi x 2 KB
  output reg [15:0] written = 16'd0,
  output reg [15:0] t_last = 16'd0,   // the last frame's time, 1024 clocks a unit
  output reg [15:0] t_max = 16'd0,

  output reg        b2_req = 1'b0,
  output reg        b2_we = 1'b0,
  output reg [18:0] b2_addr = 19'd0,
  output reg  [7:0] b2_wdata = 8'd0,
  input             b2_ack,
  input       [7:0] b2_rdata
);

  localparam [18:0] SLOT = 19'd38400;

  // ---- states ----
  localparam S_IDLE = 5'd0, S_HDR = 5'd1, S_BAND = 5'd2, S_SKY = 5'd3, S_CLR = 5'd4, S_TRI = 5'd5,
             S_BBOX = 5'd6, S_REST = 5'd7, S_SET = 5'd8, S_RAST = 5'd9, S_DRAIN = 5'd10, S_ENC = 5'd11,
             S_ENCRD = 5'd12, S_ENCWR = 5'd13, S_CG = 5'd14, S_DONE = 5'd15, S_BUS = 5'd16;
  reg  [4:0] st = S_IDLE, ret = S_IDLE;
  reg  [7:0] rd = 8'd0;                 // the last byte read

  reg [15:0] n = 16'd0;
  reg  [7:0] slot = 8'd0;
  reg [18:0] slot_a = 19'd0;
  reg [25:0] tclk = 26'd0;
  wire       par = n[0];
  wire [18:0] scene = {scene_hi, 11'd0};

  reg [15:0] nd = 16'd0, ns = 16'd0;
  reg  [2:0] j = 3'd0;                  // the band in order
  wire [2:0] band = par ? (j == 3'd5 ? 3'd0 : j + 3'd1) : j;
  wire [7:0] y0 = {band, 5'd0};
  reg  [5:0] sky [0:31];
  reg [12:0] cnt = 13'd0;               // a byte, pixel or clear counter
  reg [15:0] ti = 16'd0;                // the triangle
  reg [18:0] tp = 19'd0;                // its address
  reg  [7:0] tb [0:47];                 // its bytes
  wire       passb = ti >= nd;

  // ---- the triangle's fields ----
  wire [7:0] px0 = tb[0], px1 = tb[1], py0 = tb[2], py1 = tb[3];
  wire signed [23:0] vx0 = {tb[6], tb[5], tb[4]},   vy0 = {tb[9], tb[8], tb[7]};
  wire signed [23:0] vx1 = {tb[12], tb[11], tb[10]}, vy1 = {tb[15], tb[14], tb[13]};
  wire signed [23:0] vx2 = {tb[18], tb[17], tb[16]}, vy2 = {tb[21], tb[20], tb[19]};
  wire       [15:0] iz0 = {tb[23], tb[22]};
  wire signed [31:0] a16 = {tb[27], tb[26], tb[25], tb[24]}, b16 = {tb[31], tb[30], tb[29], tb[28]};
  wire signed [15:0] mw0 = {tb[33], tb[32]};
  wire signed [31:0] ma16 = {tb[37], tb[36], tb[35], tb[34]}, mb16 = {tb[41], tb[40], tb[39], tb[38]};
  wire [3:0] t_m = tb[42][3:0], t_m2 = tb[42][7:4];
  wire [7:0] t_f = tb[43], t_s = tb[44], t_a = tb[45], t_pat = tb[46];
  wire [1:0] t_terr = tb[47][1:0], t_shadow = tb[47][3:2];
  wire       t_fine = tb[47][4], t_mwp = tb[47][5], t_ap = tb[47][6];

  wire [7:0] ya = (py0 > y0) ? py0 : y0;
  wire [7:0] yb = (py1 < y0 + 8'd31) ? py1 : y0 + 8'd31;
  wire signed [24:0] PX = {13'd0, px0, 4'd8};           // 16 x + 8
  wire signed [24:0] PY = {13'd0, ya, 4'd8};
  wire [9:0] sh_s = 10'd4 + ((({4'd0, t_s[5:0]} - 10'd4) * 10'd6) >> 4);   // in a shadow: 4 + 6/16 of the rest

  // the edges a -> b: (0, 1), (1, 2), (2, 0)
  wire signed [24:0] dx0 = vx1 - vx0, dy0 = vy1 - vy0;
  wire signed [24:0] dx1 = vx2 - vx1, dy1 = vy2 - vy1;
  wire signed [24:0] dx2 = vx0 - vx2, dy2 = vy0 - vy2;

  // ---- setup: ten products on one multiplier, pipelined (96 MHz): the operands registered, the
  // two halves of the 32-bit one multiplied apart and registered, then summed: step k's operands
  // are product k in pr at step k + 3 ----
  reg  signed [31:0] ma;                // (combinational: the step's operands)
  reg  signed [24:0] mb;
  reg  signed [31:0] ma_q = 32'sd0;
  reg  signed [24:0] mb_q = 25'sd0;
  reg  signed [41:0] pp_hi = 42'sd0;    // ma[31:16] (signed) x mb
  reg  signed [41:0] pp_lo = 42'sd0;    // ma[15:0] (unsigned) x mb
  reg  signed [56:0] pr = 57'sd0;
  always @(posedge clk) begin
    ma_q <= ma; mb_q <= mb;
    pp_hi <= $signed(ma_q[31:16]) * mb_q;
    pp_lo <= $signed({1'b0, ma_q[15:0]}) * mb_q;
    pr <= ($signed(pp_hi) <<< 16) + pp_lo;
  end
  reg  [3:0] sk = 4'd0;                 // the setup step
  reg  signed [56:0] p_hold = 57'sd0;

  // the running sums: the edge functions, Z (iz0 folded in, Q16), the blend or opacity plane
  reg signed [53:0] E0, E1, E2, R0, R1, R2;    // at (x, y), at (px0, y)
  reg signed [28:0] EX0, EX1, EX2, EY0, EY1, EY2;
  reg signed [59:0] S, RS, W, RW;
  reg signed [35:0] SX, SY, WX, WY;
  reg tl0, tl1, tl2;
  reg [7:0] x = 8'd0, y = 8'd0;
  reg [5:0] s_lit = 6'd0, s_sh = 6'd0;

  always @* begin
    case (sk)
      4'd0: begin ma = {{7{dx0[24]}}, dx0}; mb = PY - {vy0[23], vy0}; end
      4'd1: begin ma = {{7{dy0[24]}}, dy0}; mb = PX - {vx0[23], vx0}; end
      4'd2: begin ma = {{7{dx1[24]}}, dx1}; mb = PY - {vy1[23], vy1}; end
      4'd3: begin ma = {{7{dy1[24]}}, dy1}; mb = PX - {vx1[23], vx1}; end
      4'd4: begin ma = {{7{dx2[24]}}, dx2}; mb = PY - {vy2[23], vy2}; end
      4'd5: begin ma = {{7{dy2[24]}}, dy2}; mb = PX - {vx2[23], vx2}; end
      4'd6: begin ma = a16;  mb = PX - {vx0[23], vx0}; end
      4'd7: begin ma = b16;  mb = PY - {vy0[23], vy0}; end
      4'd8: begin ma = ma16; mb = PX - {vx0[23], vx0}; end
      default: begin ma = mb16; mb = PY - {vy0[23], vy0}; end
    endcase
  end
  // (ma, mb are combinational from sk; step k's product is in pr at step k + 3)

  // ---- the dither tables ----
  function [3:0] b2t(input xi, input yj);
    b2t = xi ? (yj ? 4'd6 : 4'd14) : (yj ? 4'd10 : 4'd2);
  endfunction
  function [3:0] bayer(input [1:0] yy, input [1:0] xx);
    case ({yy, xx})
      4'h0: bayer = 0;  4'h1: bayer = 8;  4'h2: bayer = 2;  4'h3: bayer = 10;
      4'h4: bayer = 12; 4'h5: bayer = 4;  4'h6: bayer = 14; 4'h7: bayer = 6;
      4'h8: bayer = 3;  4'h9: bayer = 11; 4'hA: bayer = 1;  4'hB: bayer = 9;
      4'hC: bayer = 15; 4'hD: bayer = 7;  4'hE: bayer = 13; default: bayer = 5;
    endcase
  endfunction
  function [1:0] level(input [5:0] s, input fourby, input [7:0] xx, input [7:0] yy);
    reg [2:0] l, q;
    begin
      if (fourby) l = {1'b0, s[5:4]} + ((s[3:0] > bayer(yy[1:0], xx[1:0])) ? 3'd1 : 3'd0);
      else begin
        q = (s + 6'd4) >> 3;
        l = {1'b0, q[2:1]} + ((q[0] & (xx[0] ^ yy[0])) ? 3'd1 : 3'd0);
      end
      level = (l > 3'd3) ? 2'd3 : l[1:0];
    end
  endfunction

  // ---- the band's RAMs ----
  reg [15:0] zram [0:8191];
  reg  [9:0] cram [0:8191];
  reg [12:0] raddr = 13'd0, waddr = 13'd0;
  reg [15:0] zq = 16'd0, zwd = 16'd0;
  reg  [9:0] cq = 10'd0, cwd = 10'd0;
  reg        zwe = 1'b0, cwe = 1'b0;
  wire [12:0] raddr_n;                  // the address read this clock
  always @(posedge clk) begin
    zq <= zram[raddr_n];
    cq <= cram[raddr_n];
    if (zwe) zram[waddr] <= zwd;
    if (cwe) cram[waddr] <= cwd;
  end

  // ---- stage 1, from the sums at (x, y) ----
  wire in0 = ~E0[53] & ((E0 != 54'sd0) | tl0);
  wire in1 = ~E1[53] & ((E1 != 54'sd0) | tl1);
  wire in2 = ~E2[53] & ((E2 != 54'sd0) | tl2);
  wire ins = in0 & in1 & in2;              // (inside: a SystemVerilog word)
  wire [3:0] dth_p = b2t(x[0] ^ t_pat[2], y[0] ^ ~t_pat[0]);   // DTH(x + (pat >> 2), y + 3 pat + 1)
  wire [3:0] dth = b2t(x[0], y[0]);
  wire signed [43:0] izu = S[59:16];
  wire signed [43:0] wv = W[59:16];
  wire see = (t_a < 8'd16) && (t_a <= {4'd0, dth_p});
  wire acut = t_ap && (wv <= $signed({32'd0, dth_p, 8'd128}));
  wire [15:0] izc = (izu < 44'sd1) ? 16'd1 : (izu > 44'sd65535) ? 16'd65535 : izu[15:0];
  wire [3:0] mat = t_mwp ? ((wv > $signed({32'd0, dth, 8'd128})) ? t_m2 : t_m) : ((t_f > {4'd0, dth}) ? t_m2 : t_m);
  wire fourby = (mat == 4'd1) || (mat == 4'd2) || t_fine;
  wire [1:0] ll = level(s_lit, fourby, x, y), ls = level(s_sh, fourby, x, y);
  wire signed [45:0] izw = {{2{izu[43]}}, izu};
  wire signed [45:0] hi = izw + (izw >>> 4) + 46'sd2;
  wire signed [45:0] lo = izw - (izw >>> 3) - 46'sd2;
  wire [4:0] rrow = y[4:0];             // (y - y0: y0 a multiple of 32)
  wire       rastclk = (st == S_RAST);

  // stage 1's registers
  reg        s1_v = 1'b0, s1_b = 1'b0, s1_cr = 1'b0;
  reg [12:0] s1_a = 13'd0;
  reg [15:0] s1_iz = 16'd0;
  reg  [9:0] s1_c = 10'd0;
  reg signed [45:0] s1_hi = 46'sd0, s1_lo = 46'sd0;

  // ---- the encoder's place ----
  reg  [9:0] p = 10'd0;                 // the screen tile
  reg  [1:0] tr = 2'd0;                 // its row in the band
  reg  [4:0] tc = 5'd0;                 // its column
  reg  [2:0] rr = 2'd0;                 // the pixel row in it
  reg  [3:0] ec = 4'd0;                 // the pixel read (0-7), and one after for the RAM
  reg  [7:0] eb0, eb1, eb2, eb3, ec0, ec1;
  reg  [2:0] ew = 3'd0;                 // the byte written (0-5)
  reg [15:0] o1 = 16'd0, o3 = 16'd0;
  wire [7:0] ex_rd = {tc, ec[2:0] - 3'd1};      // the column of the pixel arriving (read a clock ago)
  wire [7:0] ey_rd = y0 + {tr, rr};
  wire [4:0] er    = {tr, rr};

  assign raddr_n = rastclk ? {rrow, x} : {er, tc, ec[2:0]};

  // the record offsets of screen tile p
  wire        shd = par ? (p < 10'd208) : (p >= 10'd512);
  wire [9:0]  pk = par ? p - 10'd208 : p;
  wire [9:0]  ps = par ? p : p - 10'd512;
  wire [15:0] o1_n = shd ? 16'd24576 + {ps, 5'd0} : (pk < 10'd256) ? 16'd4096 + {pk, 5'd0} : 16'd16384 + {pk - 10'd256, 5'd0};
  wire [15:0] o3_n = shd ? 16'd31232 + {ps, 4'd0} : (pk < 10'd256) ? {pk, 4'd0} : 16'd12288 + {pk - 10'd256, 4'd0};

  // the pixel arriving at the encoder: the sky where nothing was drawn
  wire [3:0] e_m = (cq[9:6] == 4'd0) ? 4'd15 : cq[9:6];
  wire [5:0] sky_s = sky[er];
  wire [1:0] e_l = (cq[9:6] == 4'd0) ? level(sky_s, 1'b0, ex_rd, ey_rd) : (cq[0] ? cq[3:2] : cq[5:4]);

  // ---- a bus access: set b2_*, ret, and go to S_BUS ----
  task bus_rd(input [18:0] a, input [4:0] back);
    begin b2_req <= 1'b1; b2_we <= 1'b0; b2_addr <= a; ret <= back; st <= S_BUS; end
  endtask
  task bus_wr(input [18:0] a, input [7:0] d, input [4:0] back);
    begin b2_req <= 1'b1; b2_we <= 1'b1; b2_addr <= a; b2_wdata <= d; ret <= back; st <= S_BUS; end
  endtask

  integer k;
  always @(posedge clk) begin
    zwe <= 1'b0; cwe <= 1'b0;
    // stage 2: the band's RAMs answered for the pixel stage 1 registered
    if (s1_v && !s1_b && s1_iz > zq) begin
      zwe <= 1'b1; cwe <= 1'b1; waddr <= s1_a; zwd <= s1_iz; cwd <= s1_c;
    end
    if (s1_v && s1_b && zq != 16'd0 && !(s1_cr && !cq[1])
        && $signed({30'd0, zq}) <= s1_hi && $signed({30'd0, zq}) >= s1_lo) begin
      cwe <= 1'b1; waddr <= s1_a; cwd <= cq | 10'd1;
    end
    s1_v <= 1'b0;
    if (st != S_IDLE) tclk <= tclk + 26'd1;

    if (!on) begin
      st <= S_IDLE; n <= 16'd0; slot <= 8'd0; slot_a <= base; written <= 16'd0; b2_req <= 1'b0;
      tclk <= 26'd0;
    end else case (st)
      S_BUS:
        if (b2_ack) begin b2_req <= 1'b0; rd <= b2_rdata; st <= ret; end

      S_IDLE:
        if ((n - used) < {8'd0, nring} && nring != 8'd0) begin
          tclk <= 26'd0; cnt <= 13'd0; st <= S_HDR;
        end
      S_HDR: begin                                       // the counts: scene + 4 .. 7
        if (cnt != 13'd0) case (cnt[2:0])
          3'd1: nd[7:0] <= rd;  3'd2: nd[15:8] <= rd;
          3'd3: ns[7:0] <= rd;  default: ns[15:8] <= rd;
        endcase
        if (cnt == 13'd4) begin j <= 3'd0; st <= S_BAND; end
        else begin cnt <= cnt + 13'd1; bus_rd(scene + 19'd4 + {16'd0, cnt[2:0]}, S_HDR); end
      end

      S_BAND: begin cnt <= 13'd0; st <= S_SKY; end
      S_SKY: begin                                       // the band's 32 rows of sky light
        if (cnt != 13'd0) sky[cnt[4:0] - 5'd1] <= rd[5:0];
        if (cnt == 13'd32) begin cnt <= 13'd0; st <= S_CLR; end
        else begin cnt <= cnt + 13'd1; bus_rd(scene + 19'd16 + {11'd0, y0} + {14'd0, cnt[4:0]}, S_SKY); end
      end
      S_CLR: begin                                       // the band's RAMs to 0
        zwe <= 1'b1; cwe <= 1'b1; waddr <= cnt; zwd <= 16'd0; cwd <= 10'd0;
        cnt <= cnt + 13'd1;
        if (cnt == 13'd8191) begin ti <= 16'd0; tp <= scene + 19'd512; st <= S_TRI; end
      end

      S_TRI:                                             // the next triangle, or the band's tiles
        if (ti == nd + ns) begin p <= {band, 7'd0} - {band, 3'd0}; tr <= 2'd0; tc <= 5'd0; rr <= 3'd0; st <= S_ENC; end
        else begin cnt <= 13'd0; st <= S_BBOX; end
      S_BBOX: begin                                      // its bounds (bytes 0-3): in the band?
        if (cnt != 13'd0) tb[cnt[1:0] - 2'd1] <= rd;     // (byte cnt - 1 arrived)
        if (cnt == 13'd4) begin                          // (rd is py1, still on its way into tb[3])
          if (rd < y0 || tb[2] > y0 + 8'd31) begin ti <= ti + 16'd1; tp <= tp + 19'd48; st <= S_TRI; end
          else begin cnt <= 13'd4; st <= S_REST; end
        end else begin cnt <= cnt + 13'd1; bus_rd(tp + {16'd0, cnt[2:0]}, S_BBOX); end
      end
      S_REST: begin                                      // bytes 4-47
        if (cnt != 13'd4) tb[cnt[5:0] - 6'd1] <= rd;
        if (cnt == 13'd48) begin sk <= 4'd0; st <= S_SET; end
        else begin cnt <= cnt + 13'd1; bus_rd(tp + {13'd0, cnt[5:0]}, S_REST); end
      end

      S_SET: begin                                       // ten products: step k's is in pr at step k + 3
        sk <= sk + 4'd1;
        case (sk)
          4'd3:  p_hold <= pr;                            // dx0 (PY - y0)
          4'd4:  E0 <= p_hold - pr;                       // - dy0 (PX - x0)
          4'd5:  p_hold <= pr;
          4'd6:  E1 <= p_hold - pr;
          4'd7:  p_hold <= pr;
          4'd8:  E2 <= p_hold - pr;
          4'd9:  p_hold <= pr;                            // a16 (PX - x0)
          4'd10: S <= p_hold + pr + $signed({28'd0, iz0, 16'd0});
          4'd11: p_hold <= pr;                            // ma16 (PX - x0)
          default: ;
        endcase
        if (sk == 4'd12) begin                           // + mb16 (PY - y0): the plane at (px0, ya)
          R0 <= E0; R1 <= E1; R2 <= E2; RS <= S;
          RW <= p_hold + pr + $signed({{28{mw0[15]}}, mw0, 16'd0});
          W  <= p_hold + pr + $signed({{28{mw0[15]}}, mw0, 16'd0});
          EX0 <= -({{4{dy0[24]}}, dy0} <<< 4); EY0 <= {{4{dx0[24]}}, dx0} <<< 4;
          EX1 <= -({{4{dy1[24]}}, dy1} <<< 4); EY1 <= {{4{dx1[24]}}, dx1} <<< 4;
          EX2 <= -({{4{dy2[24]}}, dy2} <<< 4); EY2 <= {{4{dx2[24]}}, dx2} <<< 4;
          SX <= {{4{a16[31]}}, a16} <<< 4;  SY <= {{4{b16[31]}}, b16} <<< 4;
          WX <= {{4{ma16[31]}}, ma16} <<< 4; WY <= {{4{mb16[31]}}, mb16} <<< 4;
          tl0 <= dy0[24] || (dy0 == 25'sd0 && !dx0[24] && dx0 != 25'sd0);
          tl1 <= dy1[24] || (dy1 == 25'sd0 && !dx1[24] && dx1 != 25'sd0);
          tl2 <= dy2[24] || (dy2 == 25'sd0 && !dx2[24] && dx2 != 25'sd0);
          s_lit <= t_s[5:0];
          s_sh  <= (t_s > 8'd4) ? sh_s[5:0] : t_s[5:0];
          x <= px0; y <= ya;
          st <= S_RAST;
        end
      end

      S_RAST: begin                                      // a pixel a clock
        s1_v  <= passb ? ins : (ins & ~see & ~acut);
        s1_b  <= passb;
        s1_cr <= (t_shadow == 2'd2);
        s1_a  <= {rrow, x};
        s1_iz <= izc;
        s1_c  <= {mat, ll, ls, t_terr == 2'd1, 1'b0};
        s1_hi <= hi; s1_lo <= lo;
        if (x == px1) begin
          if (y == yb) st <= S_DRAIN;
          else begin
            y <= y + 8'd1; x <= px0;
            R0 <= R0 + EY0; R1 <= R1 + EY1; R2 <= R2 + EY2; RS <= RS + SY; RW <= RW + WY;
            E0 <= R0 + EY0; E1 <= R1 + EY1; E2 <= R2 + EY2; S <= RS + SY; W <= RW + WY;
          end
        end else begin
          x <= x + 8'd1;
          E0 <= E0 + EX0; E1 <= E1 + EX1; E2 <= E2 + EX2; S <= S + SX; W <= W + WX;
        end
      end
      S_DRAIN: begin ti <= ti + 16'd1; tp <= tp + 19'd48; st <= S_TRI; end   // (stage 2 lands this clock)

      S_ENC: begin                                       // a tile row: its offsets, then 8 pixels read
        o1 <= o1_n; o3 <= o3_n; ec <= 4'd0; st <= S_ENCRD;
      end
      S_ENCRD: begin
        // raddr_n reads pixel ec (0-7); its colour arrives a clock later
        if (ec != 4'd0) begin
          eb0 <= {eb0[6:0], e_m[0]}; eb1 <= {eb1[6:0], e_m[1]};
          eb2 <= {eb2[6:0], e_m[2]}; eb3 <= {eb3[6:0], e_m[3]};
          ec0 <= {ec0[6:0], e_l[0]}; ec1 <= {ec1[6:0], e_l[1]};
        end
        if (ec == 4'd8) begin ew <= 3'd0; st <= S_ENCWR; end
        else ec <= ec + 4'd1;
      end
      S_ENCWR: begin                                     // the row's 6 bytes
        ew <= ew + 3'd1;
        case (ew)
          3'd0: bus_wr(slot_a + {3'd0, o1} + {15'd0, rr, 1'b0},         eb0, S_ENCWR);
          3'd1: bus_wr(slot_a + {3'd0, o1} + {15'd0, rr, 1'b1},         eb1, S_ENCWR);
          3'd2: bus_wr(slot_a + {3'd0, o1} + 19'd16 + {15'd0, rr, 1'b0}, eb2, S_ENCWR);
          3'd3: bus_wr(slot_a + {3'd0, o1} + 19'd16 + {15'd0, rr, 1'b1}, eb3, S_ENCWR);
          3'd4: bus_wr(slot_a + {3'd0, o3} + {15'd0, rr, 1'b0},         ec0, S_ENCWR);
          3'd5: bus_wr(slot_a + {3'd0, o3} + {15'd0, rr, 1'b1},         ec1, S_ENCWR);
          default: begin                                 // the next row, tile, tile row or band
            if (rr != 3'd7) begin rr <= rr + 3'd1; st <= S_ENC; end
            else begin
              rr <= 3'd0; p <= p + 10'd1;
              if (tc != 5'd29) begin tc <= tc + 5'd1; st <= S_ENC; end
              else begin
                tc <= 5'd0;
                if (tr != 2'd3) begin tr <= tr + 2'd1; st <= S_ENC; end
                else if (j != 3'd5) begin j <= j + 3'd1; st <= S_BAND; end
                else begin cnt <= 13'd0; st <= S_CG; end
              end
            end
          end
        endcase
      end

      S_CG: begin                                        // the scene's CGRAM into the record: read, write
        if (cnt == 13'd512) st <= S_DONE;
        else begin
          cnt <= cnt + 13'd1;
          if (!cnt[0]) bus_rd(scene + 19'd256 + {11'd0, cnt[8:1]}, S_CG);
          else bus_wr(slot_a + 19'd34560 + {11'd0, cnt[8:1]}, rd, S_CG);
        end
      end

      S_DONE: begin
        n <= n + 16'd1;
        written <= n + 16'd1;
        t_last <= tclk[25:10];
        if (tclk[25:10] > t_max) t_max <= tclk[25:10];
        if (slot + 8'd1 == nring) begin slot <= 8'd0; slot_a <= base; end
        else begin slot <= slot + 8'd1; slot_a <= slot_a + SLOT; end
        st <= S_IDLE;
      end
      default: st <= S_IDLE;
    endcase
  end

endmodule
