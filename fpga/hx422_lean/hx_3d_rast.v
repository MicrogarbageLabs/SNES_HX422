`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_rast.v -- the 3D core's renderer, steps 3a and 3b (docs/3d-core.md):
//  a scene of camera-space triangles on the second bus (R3V2: r3d_ref
//  -tridump's .vtx with its corners numbered, r3d_geocheck -v2; a 64-entry
//  cache of projected corners, the tags here, the entries in the engine's
//  register file) clipped at the near plane, projected and set up by the
//  geometry engine (hx_3d_geo.v, microcoded), then rastered band by band
//  into on-chip Z and colour, shaded, dithered and encoded into the
//  player's ring, frame after frame. The specification is emu/r3d_back.h
//  and emu/r3d_geo.h (g_render), byte for byte; tb/hx_3d_rast_tb.v checks
//  the ring against the model's own records and against the
//  specification's for random scenes.
//
//  Frame n: parity n & 1 (the scene's own parity is the model's; the core
//  draws the layout of the frame it's on), slot n mod nring. Six bands of
//  32 lines in the SNES's order. A band:
//    - its 32 rows of the sky's light into registers, its RAMs cleared, its
//      rows into the engine's registers;
//    - pass A: each triangle() call that draws: its band byte (outside the
//      band, one byte read; nomask: every call), its 40 other bytes into the
//      engine's registers as they arrive, then the engine's program (the
//      model's triangle() and setup(): the corners in front projected, an
//      edge across the near plane cut, the 3 or 4 corners set up as one or
//      two triangles, those culled, off the screen or not in the band
//      dropped), each triangle it hands over rastered a pixel a clock over
//      its bounds in the band;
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
//  repeat inside the pipeline, and the drain after it finishes them.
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
  input             nomask,        // the band bytes ignored (a test: the picture must be the same)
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
  localparam [18:0] CALL = 19'd20;      // an R3V2 call's bytes
  // the engine's registers the reader writes (emu/r3d_geo.h)
  localparam [8:0] R_F16 = 9'd19, R_HAZEK = 9'd20, R_Y0 = 9'd21, R_Y31 = 9'd22, R_FLAGS = 9'd23, R_W0 = 9'd29,
                   R_B0 = 9'd40, R_P0 = 9'd45, R_CACHE = 9'd128;

  // ---- states ----
  localparam S_IDLE = 5'd0, S_HDR = 5'd1, S_BAND = 5'd2, S_SKY = 5'd3, S_CLR = 5'd4, S_TRI = 5'd5,
             S_MASK = 5'd6, S_REST = 5'd7, S_SET = 5'd8, S_RAST = 5'd9, S_DRAIN = 5'd10, S_ENC = 5'd11,
             S_ENCRD = 5'd12, S_ENCWR = 5'd13, S_CG = 5'd14, S_DONE = 5'd15, S_BUS = 5'd16,
             S_GEO = 5'd17, S_NEXT = 5'd18, S_GWAIT = 5'd19, S_HDRW = 5'd20, S_BANDW = 5'd21,
             S_CRN0 = 5'd22, S_CRN1 = 5'd23, S_VF = 5'd24, S_CW = 5'd25;
  reg  [4:0] st = S_IDLE, ret = S_IDLE;
  reg  [7:0] rd = 8'd0;                 // the last byte read

  reg [15:0] n = 16'd0;
  reg  [7:0] slot = 8'd0;
  reg [18:0] slot_a = 19'd0;
  reg [25:0] tclk = 26'd0;
  wire       par = n[0];
  wire [18:0] scene = {scene_hi, 11'd0};

  reg [15:0] nd = 16'd0, ns = 16'd0, haze_k = 16'd0, f16 = 16'd0, nv = 16'd0;
  wire [18:0] vtab = scene + 19'd512;    // the vertices, 9 B each
  reg  [18:0] cbase = 19'd0;            // the calls (after the vertices)
  reg  [2:0] j = 3'd0;                  // the band in order
  wire [2:0] band = par ? (j == 3'd5 ? 3'd0 : j + 3'd1) : j;
  wire [7:0] y0 = {band, 5'd0};
  reg  [5:0] sky [0:31];
  reg [12:0] cnt = 13'd0;               // a byte, pixel or clear counter
  reg [15:0] ti = 16'd0;                // the call
  reg [18:0] tp = 19'd0;                // its address
  wire       passb = ti >= nd;

  // ---- the geometry engine ----
  reg         g_start = 1'b0, g_rdone = 1'b0;
  reg         x_we = 1'b0;
  reg   [8:0] x_wa = 9'd0;
  reg  [47:0] x_wd = 48'd0;
  wire        g_busy, o_we, g_rgo;
  wire  [4:0] o_f;
  wire [47:0] o_d;
  hx_3d_geo geo (.clk(clk), .start(g_start), .busy(g_busy), .ext_we(x_we), .ext_wa(x_wa), .ext_wd(x_wd),
    .out_we(o_we), .out_f(o_f), .out_d(o_d), .rast_go(g_rgo), .rast_done(g_rdone));

  // the call's bytes into the engine's registers: 1-6 FLAGS..PAT (7 the kind: none), 8-13 the corners'
  // vertex numbers, 14-19 their w into W0 + 3 k. Then each corner k: the cache's tag (its number mod
  // 64): a hit, or the vertex's 9 bytes read into its words (the entry, or the call's own slot if an
  // earlier corner has the entry) and the tag taken; then H, F (in front) and B (its words) for the
  // engine (emu/r3d_geo.h's g_load_call)
  reg  [23:0] asm_ = 24'd0;             // the field so far (little-endian: shifted in from the top)
  wire [23:0] asm_n = {rd, asm_[23:8]};
  reg  [15:0] ix0 = 16'd0, ix1 = 16'd0, ix2 = 16'd0;
  reg   [1:0] ck = 2'd0;                // the corner
  reg   [3:0] vb = 4'd0;                // the vertex's byte (0-8)
  reg  [18:0] va = 19'd0;               // its address
  reg   [8:0] cb = 9'd0;                // the corner's words
  reg         c_hit = 1'b0, c_front = 1'b0, c_own = 1'b0;
  reg   [1:0] wq = 2'd0;                // H, F, B written
  wire [15:0] c_ix = (ck == 2'd0) ? ix0 : (ck == 2'd1) ? ix1 : ix2;
  wire  [5:0] c_e = c_ix[5:0];
  wire        own_n = ((ck != 2'd0) && (c_e == ix0[5:0])) || ((ck == 2'd2) && (c_e == ix1[5:0]));
  wire  [8:0] cb_n = own_n ? R_P0 + {4'd0, ck, 2'd0} + {5'd0, ck, 1'b0} : R_CACHE + {1'b0, c_e, 2'd0} + {2'd0, c_e, 1'b0};
  // the tags: {valid, in front, the vertex number}, 64 of them
  reg  [17:0] tagr [0:63];
  reg  [17:0] tq = 18'd0;
  reg         tag_we = 1'b0;
  reg   [5:0] tag_wa = 6'd0;
  reg  [17:0] tag_wd = 18'd0;
  always @(posedge clk) begin
    tq <= tagr[c_e];
    if (tag_we) tagr[tag_wa] <= tag_wd;
  end
  wire        hit_n = ~own_n & tq[17] & (tq[15:0] == c_ix);
  wire        front_n = ~asm_n[23] & (asm_n[22:8] != 15'd0);   // cz >= ZNEAR (256)

  // ---- the set-up triangle the raster takes (the engine's OUT fields) ----
  reg  [7:0] px0 = 8'd0, px1 = 8'd0, py0 = 8'd0, py1 = 8'd0;
  reg signed [23:0] vx0 = 24'sd0, vy0 = 24'sd0, vx1 = 24'sd0, vy1 = 24'sd0, vx2 = 24'sd0, vy2 = 24'sd0;
  reg [15:0] iz0 = 16'd0;
  reg signed [31:0] a16 = 32'sd0, b16 = 32'sd0, ma16 = 32'sd0, mb16 = 32'sd0;
  reg signed [15:0] mw0 = 16'sd0;
  reg  [3:0] t_m = 4'd0, t_m2 = 4'd0;
  reg  [7:0] t_f = 8'd0, t_s = 8'd0, t_a = 8'd0, t_pat = 8'd0;
  reg  [1:0] t_terr = 2'd0, t_shadow = 2'd0;
  reg        t_fine = 1'b0, t_mwp = 1'b0, t_ap = 1'b0;
  always @(posedge clk)
    if (o_we) case (o_f)
      5'd0:  px0 <= o_d[7:0];
      5'd1:  px1 <= o_d[7:0];
      5'd2:  py0 <= o_d[7:0];
      5'd3:  py1 <= o_d[7:0];
      5'd4:  vx0 <= o_d[23:0];
      5'd5:  vy0 <= o_d[23:0];
      5'd6:  vx1 <= o_d[23:0];
      5'd7:  vy1 <= o_d[23:0];
      5'd8:  vx2 <= o_d[23:0];
      5'd9:  vy2 <= o_d[23:0];
      5'd10: iz0 <= o_d[15:0];
      5'd11: a16 <= o_d[31:0];
      5'd12: b16 <= o_d[31:0];
      5'd13: mw0 <= o_d[15:0];
      5'd14: ma16 <= o_d[31:0];
      5'd15: mb16 <= o_d[31:0];
      5'd16: t_s <= o_d[7:0];
      5'd17: begin t_m <= o_d[3:0]; t_m2 <= o_d[7:4]; end
      5'd18: t_f <= o_d[7:0];
      5'd19: t_a <= o_d[7:0];
      5'd20: t_pat <= o_d[7:0];
      5'd21: begin t_terr <= o_d[1:0]; t_shadow <= o_d[3:2]; t_fine <= o_d[4]; t_mwp <= o_d[5]; end
      5'd22: t_ap <= o_d[0];
      default: ;
    endcase

  wire [7:0] ya = (py0 > y0) ? py0 : y0;
  wire [7:0] yb = (py1 < y0 + 8'd31) ? py1 : y0 + 8'd31;
  wire signed [24:0] PX = {13'd0, px0, 4'd8};           // 16 x + 8
  wire signed [24:0] PY = {13'd0, ya, 4'd8};
  wire [9:0] sh_s = 10'd4 + ((({4'd0, t_s[5:0]} - 10'd4) * 10'd6) >> 4);   // in a shadow: 4 + 6/16 of the rest

  // the edges a -> b: (0, 1), (1, 2), (2, 0)
  wire signed [24:0] dx0 = vx1 - vx0, dy0 = vy1 - vy0;
  wire signed [24:0] dx1 = vx2 - vx1, dy1 = vy2 - vy1;
  wire signed [24:0] dx2 = vx0 - vx2, dy2 = vy0 - vy2;

  // ---- the raster's setup: ten products on one multiplier, pipelined (96 MHz): the operands
  // registered, the two halves of the 32-bit one multiplied apart and registered, then summed: step
  // k's operands are product k in pr at step k + 3 ----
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
  reg [12:0] waddr = 13'd0;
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
  reg  [2:0] rr8 = 3'd0;                // the pixel row in it
  reg  [3:0] ec = 4'd0;                 // the pixel read (0-7), and one after for the RAM
  reg  [7:0] eb0, eb1, eb2, eb3, ec0, ec1;
  reg  [2:0] ew = 3'd0;                 // the byte written (0-5)
  reg [15:0] o1 = 16'd0, o3 = 16'd0;
  wire [7:0] ex_rd = {tc, ec[2:0] - 3'd1};      // the column of the pixel arriving (read a clock ago)
  wire [7:0] ey_rd = y0 + {tr, rr8};
  wire [4:0] er    = {tr, rr8};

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
  task rf_wr(input [8:0] a, input [47:0] d);
    begin x_we <= 1'b1; x_wa <= a; x_wd <= d; end
  endtask

  always @(posedge clk) begin
    zwe <= 1'b0; cwe <= 1'b0;
    x_we <= 1'b0; g_start <= 1'b0; g_rdone <= 1'b0; tag_we <= 1'b0;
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
      S_HDR: begin                                       // scene + 4 .. 15: the counts, haze_k, f16, nv
        if (cnt != 13'd0) case (cnt[3:0])
          4'd1: nd[7:0] <= rd;      4'd2: nd[15:8] <= rd;
          4'd3: ns[7:0] <= rd;      4'd4: ns[15:8] <= rd;
          4'd7: haze_k[7:0] <= rd;  4'd8: haze_k[15:8] <= rd;
          4'd9: f16[7:0] <= rd;     4'd10: f16[15:8] <= rd;
          4'd11: nv[7:0] <= rd;     4'd12: nv[15:8] <= rd;
          default: ;
        endcase
        if (cnt == 13'd12) begin rf_wr(R_HAZEK, {32'd0, haze_k}); st <= S_HDRW; end
        else begin cnt <= cnt + 13'd1; bus_rd(scene + 19'd4 + {15'd0, cnt[3:0]}, S_HDR); end
      end
      S_HDRW: begin                                      // f16 to the engine; the calls past the vertices
        rf_wr(R_F16, {32'd0, f16});
        cbase <= vtab + {nv[15:0], 3'd0} + {3'd0, nv};
        j <= 3'd0; st <= S_BAND;
      end

      S_BAND: begin cnt <= 13'd0; rf_wr(R_Y0, {40'd0, y0}); st <= S_BANDW; end
      S_BANDW: begin rf_wr(R_Y31, {40'd0, y0 + 8'd31}); st <= S_SKY; end
      S_SKY: begin                                       // the band's 32 rows of sky light
        if (cnt != 13'd0) sky[cnt[4:0] - 5'd1] <= rd[5:0];
        if (cnt == 13'd32) begin cnt <= 13'd0; st <= S_CLR; end
        else begin cnt <= cnt + 13'd1; bus_rd(scene + 19'd16 + {11'd0, y0} + {14'd0, cnt[4:0]}, S_SKY); end
      end
      S_CLR: begin                                       // the band's RAMs to 0, the cache's tags empty
        zwe <= 1'b1; cwe <= 1'b1; waddr <= cnt; zwd <= 16'd0; cwd <= 10'd0;
        if (cnt < 13'd64) begin tag_we <= 1'b1; tag_wa <= cnt[5:0]; tag_wd <= 18'd0; end
        cnt <= cnt + 13'd1;
        if (cnt == 13'd8191) begin ti <= 16'd0; tp <= cbase; st <= S_TRI; end
      end

      S_TRI:                                             // the next call, or the band's tiles
        if (ti == nd + ns) begin p <= {band, 7'd0} - {band, 3'd0}; tr <= 2'd0; tc <= 5'd0; rr8 <= 3'd0; st <= S_ENC; end
        else bus_rd(tp, S_MASK);
      S_MASK:                                            // its band byte: in the band?
        if (!nomask && !rd[band]) st <= S_NEXT;
        else begin cnt <= 13'd1; bus_rd(tp + 19'd1, S_REST); end
      S_REST: begin                                      // byte cnt (1-19) arrived
        if (cnt <= 13'd6) rf_wr(R_FLAGS + {2'd0, cnt[6:0]} - 9'd1, {40'd0, rd});
        case (cnt[4:0])
          5'd8:  ix0[7:0] <= rd;  5'd9:  ix0[15:8] <= rd;
          5'd10: ix1[7:0] <= rd;  5'd11: ix1[15:8] <= rd;
          5'd12: ix2[7:0] <= rd;  5'd13: ix2[15:8] <= rd;
          5'd14, 5'd16, 5'd18: asm_[7:0] <= rd;          // a w's low byte
          5'd15: rf_wr(R_W0,        {{32{rd[7]}}, rd, asm_[7:0]});
          5'd17: rf_wr(R_W0 + 9'd3, {{32{rd[7]}}, rd, asm_[7:0]});
          5'd19: rf_wr(R_W0 + 9'd6, {{32{rd[7]}}, rd, asm_[7:0]});
          default: ;
        endcase
        if (cnt == 13'd19) begin ck <= 2'd0; st <= S_CRN0; end
        else begin cnt <= cnt + 13'd1; bus_rd(tp + {13'd0, cnt[5:0]} + 19'd1, S_REST); end
      end
      S_CRN0: st <= S_CRN1;                              // corner ck: its tag (read at c_e)
      S_CRN1: begin                                      // a hit, or its vertex read
        cb <= cb_n; c_own <= own_n; c_hit <= hit_n;
        if (hit_n) begin c_front <= tq[16]; wq <= 2'd0; st <= S_CW; end
        else begin
          vb <= 4'd0; va <= vtab + {c_ix, 3'd0} + {3'd0, c_ix};
          bus_rd(vtab + {c_ix, 3'd0} + {3'd0, c_ix}, S_VF);
        end
      end
      S_VF: begin                                        // its byte vb arrived: cx, cy, cz into its words
        asm_ <= asm_n;
        case (vb)
          4'd2: rf_wr(cb,        {{24{asm_n[23]}}, asm_n});
          4'd5: rf_wr(cb + 9'd1, {{24{asm_n[23]}}, asm_n});
          4'd8: rf_wr(cb + 9'd2, {{24{asm_n[23]}}, asm_n});
          default: ;
        endcase
        if (vb == 4'd8) begin
          c_front <= front_n;
          if (!c_own) begin tag_we <= 1'b1; tag_wa <= c_e; tag_wd <= {1'b1, front_n, c_ix}; end
          wq <= 2'd0; st <= S_CW;
        end else begin vb <= vb + 4'd1; bus_rd(va + {15'd0, vb} + 19'd1, S_VF); end
      end
      S_CW: begin                                        // H, F, B for the engine, then the next corner
        wq <= wq + 2'd1;
        case (wq)
          2'd0: rf_wr(R_W0 + {5'd0, ck, 1'b0} + {7'd0, ck} + 9'd1, {47'd0, c_hit});
          2'd1: rf_wr(R_W0 + {5'd0, ck, 1'b0} + {7'd0, ck} + 9'd2, {47'd0, c_front});
          default: begin
            rf_wr(R_B0 + {7'd0, ck}, {39'd0, cb});
            if (ck == 2'd2) st <= S_GEO;
            else begin ck <= ck + 2'd1; st <= S_CRN0; end
          end
        endcase
      end
      S_GEO: begin g_start <= 1'b1; st <= S_GWAIT; end   // (the last register written last clock)
      S_GWAIT:                                           // the engine: a triangle to draw, or done
        if (g_rgo && !g_rdone) begin sk <= 4'd0; st <= S_SET; end
        else if (!g_busy && !g_start) st <= S_NEXT;
      S_NEXT: begin ti <= ti + 16'd1; tp <= tp + CALL; st <= S_TRI; end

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
      S_DRAIN: begin g_rdone <= 1'b1; st <= S_GWAIT; end   // (stage 2 lands this clock); the engine goes on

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
          3'd0: bus_wr(slot_a + {3'd0, o1} + {15'd0, rr8, 1'b0},         eb0, S_ENCWR);
          3'd1: bus_wr(slot_a + {3'd0, o1} + {15'd0, rr8, 1'b1},         eb1, S_ENCWR);
          3'd2: bus_wr(slot_a + {3'd0, o1} + 19'd16 + {15'd0, rr8, 1'b0}, eb2, S_ENCWR);
          3'd3: bus_wr(slot_a + {3'd0, o1} + 19'd16 + {15'd0, rr8, 1'b1}, eb3, S_ENCWR);
          3'd4: bus_wr(slot_a + {3'd0, o3} + {15'd0, rr8, 1'b0},         ec0, S_ENCWR);
          3'd5: bus_wr(slot_a + {3'd0, o3} + {15'd0, rr8, 1'b1},         ec1, S_ENCWR);
          default: begin                                 // the next row, tile, tile row or band
            if (rr8 != 3'd7) begin rr8 <= rr8 + 3'd1; st <= S_ENC; end
            else begin
              rr8 <= 3'd0; p <= p + 10'd1;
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
