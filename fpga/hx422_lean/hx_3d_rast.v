`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_rast.v -- the 3D core's renderer, steps 3a and 3b (docs/3d-core.md):
//  a scene of camera-space triangles on the second bus (R3F2, the colour
//  families: r3d_ref -fam -tridump's .vtx with its corners numbered,
//  r3d_geocheck -v2; the frame's tables after its header; a 64-entry
//  cache of projected corners, the tags here, the entries in the engine's
//  register file) clipped at the near plane, projected and set up by the
//  geometry engine (hx_3d_geo.v, microcoded), then rastered band by band
//  into on-chip Z and the pixel's state, resolved by the frame's tables,
//  dithered and encoded into the player's ring (the families' record: 4
//  bytes after V2's runs), frame after frame. The specification is emu/r3d_back.h
//  and emu/r3d_geo.h (g_render), byte for byte; tb/hx_3d_rast_tb.v checks
//  the ring against the model's own records and against the
//  specification's for random scenes.
//
//  Frame n: parity n & 1 (the scene's own parity is the model's; the core
//  draws the layout of the frame it's on), slot n mod nring. First the
//  frame's tables (2,624 B, R3F_*) into their RAMs and registers. Then twelve
//  bands of 16 lines in the SNES's order (2026-11-12: 32 lines didn't fit the
//  pixel's 15 bits). A band:
//    - the cache's tags emptied (its RAMs are 0 already: the encoder clears
//      each pixel as it reads it; only the first band after on, or one cut
//      short, clears them all), its rows into the engine's registers;
//    - pass A: each triangle() call that draws: its band bit (bands 0-7 in
//      its byte 0, 8-11 in byte 7; outside the band, one byte read; nomask:
//      every call), its other bytes into the
//      engine's registers as they arrive, then the engine's program (the
//      model's triangle() and setup(): the corners in front projected, an
//      edge across the near plane cut, the 3 or 4 corners set up as one or
//      two triangles, those culled, off the screen or not in the band
//      dropped), each triangle it hands over rastered a pixel a clock over
//      its bounds in the band;
//    - pass B: the shadow casters the same way, marking;
//    - the 60 tiles encoded into the slot (8 pixels read and resolved, 6
//      bytes written a tile row).
//  Then the scene's CGRAM into the record, the families' 4 bytes, and the count.
//
//  A triangle handed over: its planes first (R_PLN, 15 clocks: the Z and the
//  blend/opacity planes' slopes from the corners' iz and w and rD, on their own
//  multiplier, as emu/r3d_geo.h g_planes; a blend plane past 32 bits is no
//  plane: the first corner's share), then the setup (R_SET), then the pixels
//  (R_RAST).
//
//  The pixel pipeline: stage 1, from the running sums at (x, y): inside
//  (three edge functions, the top-left rule), see-through, the opacity
//  plane, Z (clamped to 1-65535), the material (far snow: the larger share,
//  no dither); the band's RAMs read. Stage 2: the
//  Z test (strictly nearer) and the write. Pass B's stage 2: the mark where
//  the surface lies in the caster's depth window. A triangle's pixels never
//  repeat inside the pipeline, and the drain after it finishes them.
//
//  The band's RAMs, addressed {row, x}: Z 4096 x 16, the state 4096 x 15
//  ({material 4, light 6, the triangle's kind 2, fine, the shadow marks 2}).
//
//  The encode's resolve (r3b_encode_fam), three clocks a pixel, a pixel a
//  clock: the state and the column's sky offset read; then the sky's level
//  (by row + offset) or the material's colours and its shade by its light;
//  then BG1's colour and BG3's shade, dithered.
//
//  A scaled stamp's record (a far pine: emu/r3d_back.h r3v_stamp, r3b_stamp_draw; a call's size, bit 7 of
//  its flags): its bytes one by one and its three points into the call's own slots, its master's five
//  constants from the table (hx_3d_stamp.vh), the engine started at the stamp's program. Handed over (bit 7
//  of the flags out): its box, its corner, the texel steps, its depth, rows, lights and haze, its trunk's
//  columns and last row, in the triangle's registers. The raster: the two starts (the box's corner from the
//  stamp's, x the steps) on the setup's multiplier (steps 6 and 7 as they are: the steps in a16 and b16,
//  the corner in vx0, vy0), then a pixel a clock, a row's first after a clock for its texels' row: the
//  master's texel (hx_3d_masters.hex, 16,384 x 3: read a clock ahead of the pixel), clear, a crown's face
//  (its light by the quarter) or under the crown's lower half the trunk's columns; the haze added; the Z
//  test and the write as a triangle's.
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

  output            b2_req,
  output            b2_we,
  output     [18:0] b2_addr,
  output      [7:0] b2_wdata,
  input             b2_ack,
  input       [7:0] b2_rdata,
  // the front end's frame (hx_3d_front.v, a trial: -Front): a go, its busy and done, the map's checksum matched
  input             fr_go,
  output            fr_busy,
  output            fr_done,
  output            fr_ok
);

  reg               rb2_req = 1'b0, rb2_we = 1'b0;      // the raster's own bus requests
  reg        [18:0] rb2_addr = 19'd0;
  reg         [7:0] rb2_wdata = 8'd0;
  localparam [18:0] SLOT = 19'd38400;
  localparam [18:0] CALL = 19'd20;      // an R3F2 call's bytes
  localparam [12:0] TABN = 13'd2624;    // the frame's tables (R3F_LEN)
  // the engine's registers the reader writes (emu/r3d_geo.h)
  localparam [8:0] R_F16 = 9'd19, R_HAZEK = 9'd20, R_Y0 = 9'd21, R_Y31 = 9'd22, R_FLAGS = 9'd23, R_W0 = 9'd29,
                   R_B0 = 9'd40, R_P0 = 9'd45, R_CACHE = 9'd128,
                   R_SS = 9'd26, R_AA = 9'd27, R_SKH = 9'd63, R_F16X = 9'd103, R_YLO = 9'd105, R_YHI = 9'd111;
`include "hx_3d_stamp.vh"

  // ---- states ----
  localparam S_IDLE = 5'd0, S_HDR = 5'd1, S_BAND = 5'd2, S_TAB = 5'd3, S_CLR = 5'd4, S_TRI = 5'd5,
             S_MASK = 5'd6, S_REST = 5'd7, S_SET = 5'd8, S_RAST = 5'd9, S_DRAIN = 5'd10, S_ENC = 5'd11,
             S_ENCRD = 5'd12, S_ENCWR = 5'd13, S_CG = 5'd14, S_DONE = 5'd15, S_BUS = 5'd16,
             S_GEO = 5'd17, S_NEXT = 5'd18, S_GWAIT = 5'd19, S_HDRW = 5'd20, S_BANDW = 5'd21,
             S_CRN0 = 5'd22, S_CRN1 = 5'd23, S_VF = 5'd24, S_CW = 5'd25, S_FB = 5'd26, S_SV0 = 5'd27, S_STK = 5'd28;
  reg  [4:0] st = S_IDLE, ret = S_IDLE;
  reg  [7:0] rd = 8'd0;                 // the last byte read
  reg        clean = 1'b0;              // the band's RAMs are 0 (the encoder clears each pixel it reads)

  reg [15:0] n = 16'd0;
  reg  [7:0] slot = 8'd0;
  reg [18:0] slot_a = 19'd0;
  reg [25:0] tclk = 26'd0;
  wire       par = n[0];
  wire [18:0] scene = {scene_hi, 11'd0};

  reg [15:0] nd = 16'd0, ns = 16'd0, haze_k = 16'd0, f16 = 16'd0, nv = 16'd0;
  wire [18:0] vtab = scene + 19'd3136;   // the vertices (past the header and the tables), 9 B each
  reg  [18:0] cbase = 19'd0;            // the calls (after the vertices)
  reg  [3:0] j = 4'd0;                  // the band in order
  reg  [3:0] band = 4'd0;               // (registered: a clock behind j, which S_BAND waits out)
  always @(posedge clk) band <= par ? (j >= 4'd10 ? j - 4'd10 : j + 4'd2) : j;
  wire [7:0] y0 = {band, 4'd0};
  reg [12:0] cnt = 13'd0;               // a byte, pixel or clear counter
  // the frame's tables: the shade by {variant, material, light}; the sky's level by row (0-319) and the
  // materials' colours by {variant, material} (320-351); the sky's offset by column; the rest registers
  (* ramstyle = "M9K" *) reg [7:0] tv [0:2047];
  (* ramstyle = "M9K" *) reg [7:0] ts [0:511];
  (* ramstyle = "M9K" *) reg [7:0] to [0:127];
  reg  [7:0] vq = 8'd0, sq = 8'd0, oq = 8'd0;
  reg        tv_we = 1'b0, ts_we = 1'b0, to_we = 1'b0;
  reg [10:0] tw_a = 11'd0;
  reg  [7:0] tw_d = 8'd0;
  wire [10:0] tv_ra;
  wire  [8:0] ts_ra;
  wire  [6:0] to_ra;
  always @(posedge clk) begin
    vq <= tv[tv_ra]; sq <= ts[ts_ra]; oq <= to[to_ra];
    if (tv_we) tv[tw_a] <= tw_d;
    if (ts_we) ts[tw_a[8:0]] <= tw_d;
    if (to_we) to[tw_a[6:0]] <= tw_d;
  end
  reg  [7:0] wat0 = 8'd0, wat1 = 8'd0;  // the waters' half shades
  reg [15:0] flat = 16'd0, far = 16'd0; // the materials with a flat variant; far snow's 1/z
  reg [15:0] cgv = 16'd0;               // CGRAM's word 126 (COLDATA), and word 127's brightness
  reg  [3:0] cgb = 4'd0;
  wire [12:0] tix = cnt - 13'd1;        // (S_TAB: the byte that arrived)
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
  reg         stq = 1'b0;               // the call is a scaled stamp's record
  reg   [4:0] stm = 5'd0;               //   its master
  wire eg_start, eg_we;                                // the engine's ports: the raster's, or the front end's while it runs
  wire  [9:0] eg_entry;
  wire  [8:0] eg_wa;
  wire [47:0] eg_wd;
`ifdef HX_GE2
  // (a trial fit only: the second engine, emu/r3d_ge2.h, in the first's place: build-fpga -Core3D -Ge2. Not a core to run)
  `include "hx_3d_ge2.vh"
  hx_3d_ge2 geo (.clk(clk), .start(g_start), .entry(stq ? G2_ENTRY_ST : G2_ENTRY), .busy(g_busy), .ext_we(x_we), .ext_wa(x_wa), .ext_wd(x_wd),
    .out_we(o_we), .out_f(o_f), .out_d(o_d), .rast_go(g_rgo), .rast_done(g_rdone));
`else
  hx_3d_geo geo (.clk(clk), .start(eg_start), .entry(eg_entry), .busy(g_busy), .ext_we(eg_we), .ext_wa(eg_wa), .ext_wd(eg_wd),
    .out_we(o_we), .out_f(o_f), .out_d(o_d), .rast_go(g_rgo), .rast_done(g_rdone));
`endif

`ifdef HX_FRONT
  wire fr_busy_w, fr_done_w, fr_ok_w, fr_b2_req, fr_e_start, fr_e_we;
  wire  [9:0] fr_e_entry;
  wire  [8:0] fr_e_wa;
  wire [47:0] fr_e_wd;
  wire [18:0] fr_b2_addr;
  hx_3d_front fr (.clk(clk), .go(fr_go), .busy(fr_busy_w), .done(fr_done_w), .ok(fr_ok_w),
    .e_start(fr_e_start), .e_entry(fr_e_entry), .e_busy(g_busy), .e_we(fr_e_we), .e_wa(fr_e_wa), .e_wd(fr_e_wd),
    .e_out_we(o_we), .e_out_f(o_f), .e_out_d(o_d),
    .b2_req(fr_b2_req), .b2_addr(fr_b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata));
`else
  wire fr_busy_w = 1'b0, fr_done_w = 1'b0, fr_ok_w = 1'b0, fr_b2_req = 1'b0, fr_e_start = 1'b0, fr_e_we = 1'b0;
  wire  [9:0] fr_e_entry = 10'd0;
  wire  [8:0] fr_e_wa = 9'd0;
  wire [47:0] fr_e_wd = 48'd0;
  wire [18:0] fr_b2_addr = 19'd0;
`endif
  assign eg_start = fr_busy_w ? fr_e_start : g_start;
  assign eg_we    = fr_busy_w ? fr_e_we : x_we;
  assign eg_wa    = fr_busy_w ? fr_e_wa : x_wa;
  assign eg_wd    = fr_busy_w ? fr_e_wd : x_wd;
  assign eg_entry = fr_busy_w ? fr_e_entry : (stq ? G_ENTRY_ST : 10'd0);
  assign b2_req   = fr_busy_w ? fr_b2_req : rb2_req;
  assign b2_we    = fr_busy_w ? 1'b0 : rb2_we;
  assign b2_addr  = fr_busy_w ? fr_b2_addr : rb2_addr;
  assign b2_wdata = fr_busy_w ? 8'd0 : rb2_wdata;
  assign fr_busy = fr_busy_w;
  assign fr_done = fr_done_w;
  assign fr_ok = fr_ok_w;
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

  // ---- the set-up triangle: the engine's OUT fields fill the next (n_*); the raster draws the current,
  // copied from the next at the handover, so the engine sets up the next triangle while the raster draws
  reg  [7:0] px0 = 8'd0, px1 = 8'd0, py0 = 8'd0, py1 = 8'd0;
  reg signed [23:0] vx0 = 24'sd0, vy0 = 24'sd0, vx1 = 24'sd0, vy1 = 24'sd0, vx2 = 24'sd0, vy2 = 24'sd0;
  reg [15:0] iz0 = 16'd0, iz1 = 16'd0, iz2 = 16'd0;
  reg signed [31:0] a16 = 32'sd0, b16 = 32'sd0, ma16 = 32'sd0, mb16 = 32'sd0;   // (worked out here: R_PLN)
  reg signed [15:0] mw0 = 16'sd0, mw1 = 16'sd0, mw2 = 16'sd0;
  reg signed [27:0] rdv = 28'sd0;                                        // rD, recip30 of twice the area
  reg  [3:0] t_m = 4'd0, t_m2 = 4'd0;
  reg  [7:0] t_f = 8'd0, t_s = 8'd0, t_a = 8'd0, t_pat = 8'd0;
  reg  [1:0] t_terr = 2'd0, t_shadow = 2'd0;
  reg        t_fine = 1'b0, t_mwp = 1'b0, t_ap = 1'b0;
  reg        r_pb = 1'b0;                  // the current is a shadow caster (pass B)
  reg  [7:0] n_px0 = 8'd0, n_px1 = 8'd0, n_py0 = 8'd0, n_py1 = 8'd0;
  reg signed [23:0] n_vx0 = 24'sd0, n_vy0 = 24'sd0, n_vx1 = 24'sd0, n_vy1 = 24'sd0, n_vx2 = 24'sd0, n_vy2 = 24'sd0;
  reg [15:0] n_iz0 = 16'd0, n_iz1 = 16'd0, n_iz2 = 16'd0;
  reg signed [15:0] n_mw0 = 16'sd0, n_mw1 = 16'sd0, n_mw2 = 16'sd0;
  reg signed [27:0] n_rd = 28'sd0;
  reg  [7:0] n_mm = 8'd0, n_f = 8'd0, n_s = 8'd0, n_a = 8'd0, n_pat = 8'd0, n_fl = 8'd0;
  reg        n_ap = 1'b0;
  always @(posedge clk)
    if (o_we) case (o_f)
      5'd0:  n_px0 <= o_d[7:0];
      5'd1:  n_px1 <= o_d[7:0];
      5'd2:  n_py0 <= o_d[7:0];
      5'd3:  n_py1 <= o_d[7:0];
      5'd4:  n_vx0 <= o_d[23:0];
      5'd5:  n_vy0 <= o_d[23:0];
      5'd6:  n_vx1 <= o_d[23:0];
      5'd7:  n_vy1 <= o_d[23:0];
      5'd8:  n_vx2 <= o_d[23:0];
      5'd9:  n_vy2 <= o_d[23:0];
      5'd10: n_iz0 <= o_d[15:0];
      5'd11: n_iz1 <= o_d[15:0];
      5'd12: n_iz2 <= o_d[15:0];
      5'd13: n_mw0 <= o_d[15:0];
      5'd14: n_mw1 <= o_d[15:0];
      5'd15: n_mw2 <= o_d[15:0];
      5'd16: n_s <= o_d[7:0];
      5'd17: n_mm <= o_d[7:0];
      5'd18: n_f <= o_d[7:0];
      5'd19: n_a <= o_d[7:0];
      5'd20: n_pat <= o_d[7:0];
      5'd21: n_fl <= o_d[7:0];
      5'd22: n_ap <= o_d[0];
      5'd23: n_rd <= o_d[27:0];
      default: ;
    endcase
  // the raster's own states (it runs alongside the reader and the engine): the planes, the setup, the pixels, the drain
  localparam R_IDLE = 4'd0, R_SET = 4'd1, R_RAST = 4'd2, R_DRAIN = 4'd3, R_PLN = 4'd4,
             R_SSET = 4'd5, R_SROW = 4'd6, R_SR = 4'd7, R_SFL = 4'd8, R_SFL2 = 4'd9;   // (a scaled stamp's: its starts, a row's texels, its pixels, the last one's way to stage 1)
  reg  [3:0] rs = R_IDLE;

  wire [7:0] ya = (py0 > y0) ? py0 : y0;
  wire [7:0] yb = (py1 < y0 + 8'd15) ? py1 : y0 + 8'd15;
  wire signed [24:0] PX = {13'd0, px0, 4'd8};           // 16 x + 8
  wire signed [24:0] PY = {13'd0, ya, 4'd8};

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
  // (their widths, 2026-11-13: a corner is within the guard band, +-2^18 16ths, so an edge's difference is under
  // 2^19 + 1 and a pixel's distance from a corner under 2^18.02: an edge function under 2^38.1, 42 bits; a plane's
  // slope is 32 bits, so its value at a pixel is under 2^51, 54 bits. They were 54 and 60)
  reg signed [41:0] E0, E1, E2, R0, R1, R2;    // at (x, y), at (px0, y)
  reg signed [28:0] EX0, EX1, EX2, EY0, EY1, EY2;
  reg signed [53:0] S, RS, W, RW;
  reg signed [35:0] SX, SY, WX, WY;
  reg tl0, tl1, tl2;
  reg [7:0] x = 8'd0, y = 8'd0;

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

  // ---- the planes (R_PLN, before the setup): the engine hands over the corners' iz and w and rD; the Z
  // plane's slopes (a16, b16) and the blend or opacity plane's (ma16, mb16) are worked out here, width for
  // width as the engine's program did (emu/r3d_geo.h g_planes): N = dy2 dv1 - dy1 dv2, M = dx1 dv2 - dx2 dv1
  // (exact: |N| < 2^38), then (N x rD) >> 14, of which 32 bits. One 40 x 28 multiplier, pipelined as the
  // setup's (operands, two half-products, the sum): step k's product is in qp at step k + 3 ----
  wire signed [24:0] pdx1 = vx1 - vx0, pdy1 = vy1 - vy0, pdx2 = vx2 - vx0, pdy2 = vy2 - vy0;
  wire signed [16:0] pdz1 = {1'b0, iz1} - {1'b0, iz0}, pdz2 = {1'b0, iz2} - {1'b0, iz0};
  wire signed [16:0] pdw1 = {mw1[15], mw1} - {mw0[15], mw0}, pdw2 = {mw2[15], mw2} - {mw0[15], mw0};
  reg  [3:0] pk = 4'd0;                 // the plane step
  reg  signed [39:0] qa_q = 40'sd0;
  reg  signed [27:0] qb_q = 28'sd0;
  reg  signed [47:0] qh = 48'sd0;       // qa[39:20] (signed) x qb
  reg  signed [48:0] ql = 49'sd0;       // qa[19:0] (unsigned) x qb
  reg  signed [67:0] qp = 68'sd0;
  reg  signed [47:0] q_hold = 48'sd0;
  reg  signed [39:0] pna = 40'sd0, pnb = 40'sd0, pqa = 40'sd0, pqb = 40'sd0;   // the planes' numerators
  // (the step's operands: continuous assignments, not always @*, which iverilog doesn't run until an input changes)
  wire signed [39:0] qa = (pk == 4'd0 || pk == 4'd4) ? {{15{pdy2[24]}}, pdy2} :
                          (pk == 4'd1 || pk == 4'd5) ? {{15{pdy1[24]}}, pdy1} :
                          (pk == 4'd2 || pk == 4'd6) ? {{15{pdx1[24]}}, pdx1} :
                          (pk == 4'd3 || pk == 4'd7) ? {{15{pdx2[24]}}, pdx2} :
                          (pk == 4'd8) ? pna : (pk == 4'd9) ? pnb : (pk == 4'd10) ? pqa : pqb;
  wire signed [27:0] qb = (pk == 4'd0 || pk == 4'd3) ? {{11{pdz1[16]}}, pdz1} :
                          (pk == 4'd1 || pk == 4'd2) ? {{11{pdz2[16]}}, pdz2} :
                          (pk == 4'd4 || pk == 4'd7) ? {{11{pdw1[16]}}, pdw1} :
                          (pk == 4'd5 || pk == 4'd6) ? {{11{pdw2[16]}}, pdw2} : rdv;
  // a blend plane that may be past 32 bits (a sliver's): a slope's numerator and rD of 46 bits or more together
  // (r3b_bitlen: a negative's length is its complement's). The numerators are in pqa at step 9, pqb at 11
  function [5:0] blen(input [39:0] v);
    integer bi;
    begin
      blen = 6'd0;
      for (bi = 0; bi < 40; bi = bi + 1) if (v[bi]) blen = bi[5:0] + 6'd1;
    end
  endfunction
  wire [39:0] bl_in = (pk == 4'd9) ? pqa : pqb;
  reg  [5:0] bl_n = 6'd0, bl_r = 6'd0;
  reg        p_ovf = 1'b0;
  wire       q_ovf = ({1'b0, bl_n} + {1'b0, bl_r}) >= 7'd46;
  wire [3:0] f_slv = mw0[15] ? 4'd0 : (mw0 > 16'sd3840) ? 4'd15 : (mw0[11:0] + 12'd128) >> 8;   // the first corner's share
  always @(posedge clk) begin
    qa_q <= qa; qb_q <= qb;
    qh <= $signed(qa_q[39:20]) * qb_q;
    ql <= $signed({1'b0, qa_q[19:0]}) * qb_q;
    qp <= ($signed(qh) <<< 20) + ql;
  end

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
  // ---- the band's RAMs: Z, and the pixel's state {material, light, kind, fine, marks} ----
  reg [15:0] zram [0:4095];
  reg [14:0] cram [0:4095];
  reg [11:0] waddr = 12'd0;
  reg [15:0] zq = 16'd0, zwd = 16'd0;
  reg [14:0] cq = 15'd0, cwd = 15'd0;
  reg        zwe = 1'b0, cwe = 1'b0;
  wire [11:0] raddr_n;                  // the address read this clock
  always @(posedge clk) begin
    zq <= zram[raddr_n];
    cq <= cram[raddr_n];
    if (zwe) zram[waddr] <= zwd;
    if (cwe) cram[waddr] <= cwd;
  end

  // ---- stage 1, from the sums at (x, y) ----
  wire in0 = ~E0[41] & ((E0 != 42'sd0) | tl0);
  wire in1 = ~E1[41] & ((E1 != 42'sd0) | tl1);
  wire in2 = ~E2[41] & ((E2 != 42'sd0) | tl2);
  wire ins = in0 & in1 & in2;              // (inside: a SystemVerilog word)
  wire [3:0] dth_p = b2t(x[0] ^ t_pat[2], y[0] ^ ~t_pat[0]);   // DTH(x + (pat >> 2), y + 3 pat + 1)
  wire [3:0] dth = b2t(x[0], y[0]);
  wire signed [43:0] izu = {{6{S[53]}}, S[53:16]};
  wire signed [43:0] wv = {{6{W[53]}}, W[53:16]};
  wire see = (t_a < 8'd16) && (t_a <= {4'd0, dth_p});
  wire acut = t_ap && (wv <= $signed({32'd0, dth_p, 8'd128}));
  wire [15:0] izc = (izu < 44'sd1) ? 16'd1 : (izu > 44'sd65535) ? 16'd65535 : izu[15:0];
  // far snow (a triangle with material 12, the pixel's 1/z at most `far`): the larger share, no dither
  wire farsn = ((t_m == 4'd12) || (t_m2 == 4'd12)) && (far != 16'd0)
               && ((izu <= $signed({28'd0, far})) || (&far));
  wire [3:0] mat = t_mwp ? ((farsn ? (wv >= 44'sd2048) : (wv > $signed({32'd0, dth, 8'd128}))) ? t_m2 : t_m)
                         : ((farsn ? (t_f >= 8'd8) : (t_f > {4'd0, dth})) ? t_m2 : t_m);
  wire signed [45:0] izw = {{2{izu[43]}}, izu};
  wire signed [45:0] hi = izw + (izw >>> 4) + 46'sd2;
  wire signed [45:0] lo = izw - (izw >>> 3) - 46'sd2;
  wire [3:0] rrow = y[3:0];             // (y - y0: y0 a multiple of 16)

  // ---- a scaled stamp's pixels. The current's registers: its box px0..py1, 16 x its corner + 8 in vx0, vy0, the
  // texel steps in a16 (across) and b16 (down), its depth iz0, its rows iz1, its lights mw0-2, t_s and the
  // trunk's t_a, the haze t_pat, its quarter t_f, its master {t_m2, t_m}, the trunk's columns vx1..vx2 and
  // last row vy1. (xr, yr) runs two clocks ahead of (x, y): its texel is read for it (the ROM's two registers) ----
  reg  [21:0] sU = 22'd0, sU0 = 22'd0, sV = 22'd0;   // the texel's place, 6.16: at xr; at the row's first; the row's
                                        //   (a box's pixel is within the stamp: under 64 texels; past the crown's rows sV isn't used)
  reg  [13:0] srb = 14'd0;              // the row's texels
  reg   [7:0] xr = 8'd0, yr = 8'd0;
  reg  [17:0] sdy = 18'd0;              // yr - the stamp's first row
  reg   [7:0] x1 = 8'd0, y1 = 8'd0;     // (the clock between)
  reg         v1 = 1'b0, si1 = 1'b0, tk1 = 1'b0;
  reg         sx_v = 1'b0, sx_in = 1'b0, sx_tk = 1'b0;   // (x, y) is a stamp's pixel; in the crown's rows; in the trunk's rows and columns
  wire  [4:0] s_m = {t_m2[0], t_m};
  // (the master's constants a register on: the master is the current's from its handover, set-up clocks before a
  // texel is read; from the table straight to the ROM's address was the core's longest path)
  reg   [4:0] s_w1 = 5'd0, s_r1 = 5'd0, s_mw = 5'd0;
  reg  [13:0] s_off = 14'd0;
  always @(posedge clk) begin
    s_mw <= st_k(s_m, 3'd3); s_w1 <= st_k(s_m, 3'd3) - 5'd1; s_r1 <= st_k(s_m, 3'd4) - 5'd1; s_off <= st_off(s_m);
  end
  wire  [4:0] s_tu = (sU[21:16] > {1'b0, s_w1}) ? s_w1 : sU[20:16];
  wire  [4:0] s_tv = (sV[21:16] > {1'b0, s_r1}) ? s_r1 : sV[20:16];
  wire  [9:0] s_tvw = s_tv * s_mw;
  (* ramstyle = "M9K" *) reg [2:0] mrom [0:16383];
  initial $readmemh("hx_3d_masters.hex", mrom);
  reg   [2:0] mq0 = 3'd0, mq = 3'd0;
  reg   [1:0] mli = 2'd0;               // the texel's light: its face less 1, plus the stamp's quarter (the
                                        //   quarter is the current's from its handover: worked beside the ROM's
                                        //   second register, off the pixel's path)
  always @(posedge clk) begin mq0 <= mrom[srb + {9'd0, s_tu}]; mq <= mq0; mli <= mq0[1:0] - 2'd1 + t_f[1:0]; end
  wire  [2:0] s_tex = sx_in ? mq : 3'd0;
  wire        s_trk = (s_tex == 3'd0) && sx_tk;
  wire  [1:0] s_li = mli;               // (read only for a face: s_tex != 0, so mq is the texel)
  wire  [5:0] s_l = s_trk ? t_a[5:0] : (s_li == 2'd0) ? mw0[5:0] : (s_li == 2'd1) ? mw1[5:0] : (s_li == 2'd2) ? mw2[5:0] : t_s[5:0];
  wire  [6:0] s_lh = {1'b0, s_l} + {1'b0, t_pat[5:0]};
  wire  [5:0] s_lt = (s_lh > 7'd48) ? 6'd48 : s_lh[5:0];
  wire       rastclk = (rs == R_RAST) | sx_v;

  // stage 1's registers
  reg        s1_v = 1'b0, s1_b = 1'b0, s1_cr = 1'b0;
  reg  [1:0] s1_sh = 2'd0;
  reg [11:0] s1_a = 12'd0;
  reg [15:0] s1_iz = 16'd0;
  reg [14:0] s1_c = 15'd0;
  reg signed [45:0] s1_hi = 46'sd0, s1_lo = 46'sd0;

  // ---- the encoder's place (the drainer works out the record's offsets) ----
  reg        tr = 1'b0;                 // the tile row in the band
  reg  [4:0] tc = 5'd0;                 // its column
  reg  [2:0] rr8 = 3'd0;                // the pixel row in it
  reg  [3:0] ec = 4'd0;                 // the pixel read (0-7), then two more for the RAMs
  reg  [7:0] eb0, eb1, eb2, eb3, ec0, ec1;
  wire [7:0] ex_rd = {tc, ec[2:0] - 3'd1};      // the column of the pixel arriving (read a clock ago)
  wire [3:0] er    = {tr, rr8};
  wire [7:0] ey_rd = {band, er};

  assign raddr_n = rastclk ? {rrow, x} : {er, tc, ec[2:0]};

  // the resolve (r3b_encode_fam). The pixel read this clock: its column's sky offset too
  wire [7:0] ex_n = {tc, ec[2:0]};
  assign to_ra = (ex_n < 8'd120) ? 7'd119 - ex_n[6:0] : ex_n[6:0] - 7'd120;
  // the pixel arriving (its state in cq, its column's offset in oq): the sky where nothing was drawn, and
  // material 15 (a cloud's sky-coloured part); else the light (a shadow's cut: 4 + 6/16 of the rest), the variant
  wire [3:0] e_m = cq[14:11];
  wire       e_sky = (e_m == 4'd0) || (e_m == 4'd15);
  wire [5:0] e_s0 = cq[10:5];
  wire [8:0] e_cut = ({3'd0, e_s0} - 9'd4) * 9'd6;
  wire [5:0] e_s = ((cq[1:0] != 2'd0) && (e_s0 > 6'd4)) ? 6'd4 + {1'b0, e_cut[8:4]} : e_s0;
  wire       e_var = flat[e_m] & cq[3];
  assign ts_ra = e_sky ? {1'b0, ey_rd} + {1'b0, oq} : 9'd320 + {4'd0, e_var, e_m};
  assign tv_ra = {e_var, e_m, e_s};
  // a clock on: the sky's level (sq) or the colours (sq) and the shade in 16ths (vq), with what the pixel was
  reg        p1_sky = 1'b0, p1_fine = 1'b0, p1_mk = 1'b0;
  reg  [3:0] p1_m = 4'd0;
  reg  [1:0] p1_x = 2'd0, p1_y = 2'd0;
  wire [3:0] r_by = bayer(p1_y, p1_x);
  wire       r_chk = p1_x[0] ^ p1_y[0];
  wire [4:0] r_k3 = {1'b0, sq[7:4]} + ((sq[3:0] > r_by) ? 5'd1 : 5'd0);
  wire [7:0] r_wh = (p1_m == 4'd1) ? wat0 : wat1;
  wire [8:0] r_wv = {2'd0, r_wh[7:1]} + ((r_wh[0] & r_chk) ? 9'd1 : 9'd0);       // water: its shade, a half a checkerboard
  wire [8:0] r_fv = ({1'b0, vq} + {5'd0, r_by}) >> 4;                           // fine: the 4 x 4
  wire [8:0] r_hh = ({1'b0, vq} + 9'd4) >> 3;                                   // else to a half
  wire [8:0] r_hv = {1'b0, r_hh[8:1]} + ((r_hh[0] & r_chk) ? 9'd1 : 9'd0);
  wire       r_wat = (p1_m == 4'd1) || (p1_m == 4'd2);
  wire [8:0] r_v9 = r_wat ? ((p1_mk && r_wv == 9'd0) ? 9'd0 : r_wv - {8'd0, p1_mk}) : p1_fine ? r_fv : r_hv;
  wire [2:0] r_v = (r_v9 > 9'd7) ? 3'd7 : r_v9[2:0];
  wire [3:0] e_e1 = p1_sky ? 4'd0 : r_v[2] ? sq[7:4] : sq[3:0];
  wire [1:0] e_e3 = p1_sky ? ((r_k3 > 5'd3) ? 2'd3 : r_k3[1:0]) : ~r_v[1:0];

  // ---- the encoded band, buffered: a tile row's 6 bytes a word (480 a band), written at a pixel a
  // clock; the drainer writes them into the slot while the next band's geometry runs ----
  reg [47:0] ebuf [0:511];
  reg  [8:0] eidx = 9'd0;                 // the encoder's word
  reg        ebwe = 1'b0;
  reg  [8:0] ebwa = 9'd0;
  reg [47:0] ebwd = 48'd0;
  localparam D_IDLE = 2'd0, D_RD = 2'd1, D_LAT = 2'd2, D_WR = 2'd3;
  reg  [1:0] ds = D_IDLE;
  reg  [8:0] didx = 9'd0;                 // the drainer's word
  reg [47:0] dq = 48'd0, dword = 48'd0;
  reg  [9:0] dp = 10'd0;                  // its tile
  reg  [2:0] drr = 3'd0, dw = 3'd0;
  reg [15:0] do1 = 16'd0, do3 = 16'd0;
  always @(posedge clk) begin
    if (ebwe) ebuf[ebwa] <= ebwd;
    dq <= ebuf[didx];
  end
  // the record offsets of screen tile dp (CHR 1, CHR 3): the shared slots (past the families' 4 bytes), or
  // the parity's own
  wire        dshd = par ? (dp < 10'd208) : (dp >= 10'd512);
  wire [9:0]  dpk = par ? dp - 10'd208 : dp;
  wire [9:0]  dps = par ? dp : dp - 10'd512;
  wire [15:0] do1_n = dshd ? 16'd24580 + {dps, 5'd0} : (dpk < 10'd256) ? 16'd4096 + {dpk, 5'd0} : 16'd16384 + {dpk - 10'd256, 5'd0};
  wire [15:0] do3_n = dshd ? 16'd31236 + {dps, 4'd0} : (dpk < 10'd256) ? {dpk, 4'd0} : 16'd12288 + {dpk - 10'd256, 4'd0};

  // ---- the prefetcher: the band's next call in the band (its 20 bytes) read ahead while the engine
  // works on this one; the reader takes it from pbuf ----
  localparam P_OFF = 2'd0, P_MASK = 2'd1, P_BYTES = 2'd2, P_HOLD = 2'd3;
  reg  [1:0] pst = P_OFF;
  reg [15:0] pi = 16'd0, pidx = 16'd0;    // the call it's at; the one in pbuf
  reg [18:0] pp = 19'd0;
  reg  [4:0] pcnt = 5'd0;
  reg  [7:0] pbuf [0:19];
  wire [7:0] pb = pbuf[cnt[4:0]];         // (the reader's byte)
  reg        pvalid = 1'b0, pend = 1'b0;   // pbuf holds a call; the band's calls are all read
  reg        p_req = 1'b0, p_ack = 1'b0;
  reg [18:0] p_a = 19'd0;
  reg  [7:0] p_rd = 8'd0;

  // ---- the bus port, shared round the three: the reader's (and the CGRAM's) accesses, the
  // drainer's writes, the prefetcher's reads ----
  reg        m_req = 1'b0, m_we = 1'b0, m_ack = 1'b0;
  reg [18:0] m_a = 19'd0;
  reg  [7:0] m_d = 8'd0, m_rd = 8'd0;
  reg        d_req = 1'b0, d_ack = 1'b0;
  reg [18:0] d_a = 19'd0;
  reg  [7:0] d_d = 8'd0;
  reg        ab_busy = 1'b0;
  reg  [1:0] ab_who = 2'd0, ab_last = 2'd0;   // who has it (0 the reader, 1 the drainer, 2 the prefetcher); who had it last
  // (a request in its ack's clock is the one just served: its client drops it on that edge)
  wire       wm = m_req & ~m_ack, wd = d_req & ~d_ack, wp = p_req & ~p_ack;
  wire [1:0] pick = (ab_last == 2'd0) ? (wd ? 2'd1 : wp ? 2'd2 : 2'd0)
                  : (ab_last == 2'd1) ? (wp ? 2'd2 : wm ? 2'd0 : 2'd1)
                  :                     (wm ? 2'd0 : wd ? 2'd1 : 2'd2);
  always @(posedge clk) begin
    m_ack <= 1'b0; d_ack <= 1'b0; p_ack <= 1'b0;
    if (!on) begin ab_busy <= 1'b0; rb2_req <= 1'b0; end
    else if (ab_busy) begin
      if (b2_ack) begin
        rb2_req <= 1'b0; ab_busy <= 1'b0; ab_last <= ab_who;
        case (ab_who)
          2'd0: begin m_ack <= 1'b1; m_rd <= b2_rdata; end
          2'd1: d_ack <= 1'b1;
          default: begin p_ack <= 1'b1; p_rd <= b2_rdata; end
        endcase
      end
    end else if (wm | wd | wp) begin
      ab_busy <= 1'b1; ab_who <= pick; rb2_req <= 1'b1;
      case (pick)
        2'd0: begin rb2_we <= m_we; rb2_addr <= m_a; rb2_wdata <= m_d; end
        2'd1: begin rb2_we <= 1'b1; rb2_addr <= d_a; rb2_wdata <= d_d; end
        default: begin rb2_we <= 1'b0; rb2_addr <= p_a; end
      endcase
    end
  end

  // ---- a bus access: ask the port, and go to S_BUS ----
  task bus_rd(input [18:0] a, input [4:0] back);
    begin m_req <= 1'b1; m_we <= 1'b0; m_a <= a; ret <= back; st <= S_BUS; end
  endtask
  task bus_wr(input [18:0] a, input [7:0] d, input [4:0] back);
    begin m_req <= 1'b1; m_we <= 1'b1; m_a <= a; m_d <= d; ret <= back; st <= S_BUS; end
  endtask
  task rf_wr(input [8:0] a, input [47:0] d);
    begin x_we <= 1'b1; x_wa <= a; x_wd <= d; end
  endtask

  always @(posedge clk) begin
    zwe <= 1'b0; cwe <= 1'b0;
    x_we <= 1'b0; g_start <= 1'b0; g_rdone <= 1'b0; tag_we <= 1'b0; ebwe <= 1'b0;
    v1 <= 1'b0; sx_v <= v1;                              // a stamp's pixel on its way to (x, y)
    if (v1) begin x <= x1; y <= y1; sx_in <= si1; sx_tk <= tk1; end
    tv_we <= 1'b0; ts_we <= 1'b0; to_we <= 1'b0;
    // the encoder's pixel, a clock after its state arrived
    p1_sky <= e_sky; p1_fine <= cq[2]; p1_mk <= cq[0]; p1_m <= e_m; p1_x <= ex_rd[1:0]; p1_y <= ey_rd[1:0];
    // stage 2: the band's RAMs answered for the pixel stage 1 registered. (What would be written is set for
    // every pixel and the tests give the two enables alone: Z's answer through its test to the address's and
    // the data's enables was the core's longest path. Nothing reads them but a write. The state's data by
    // two ifs, not one ?: (the same logic; Quartus made that form 350 LE larger: it gave up the registers'
    // own load inputs on ~170 of the raster's.)
    if (s1_v) begin waddr <= s1_a; zwd <= s1_iz; end
    if (s1_v && !s1_b) cwd <= s1_c;
    if (s1_v && s1_b) cwd <= cq | {13'd0, s1_sh};
    if (s1_v && !s1_b && s1_iz > zq) begin
      zwe <= 1'b1; cwe <= 1'b1;
    end
    if (s1_v && s1_b && zq != 16'd0 && !(s1_cr && cq[4:3] != 2'd1)   // (a crease marks plain ground only)
        && $signed({30'd0, zq}) <= s1_hi && $signed({30'd0, zq}) >= s1_lo) begin
      cwe <= 1'b1;
    end
    s1_v <= 1'b0;
    if (st != S_IDLE) tclk <= tclk + 26'd1;

    if (!on) begin
      st <= S_IDLE; n <= 16'd0; slot <= 8'd0; slot_a <= base; written <= 16'd0; m_req <= 1'b0;
      tclk <= 26'd0; clean <= 1'b0;                     // (a band cut short leaves its RAMs dirty)
    end else case (st)
      S_BUS:
        if (m_ack) begin m_req <= 1'b0; rd <= m_rd; st <= ret; end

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
        j <= 4'd0; cnt <= 13'd0; st <= S_TAB;
      end
      S_TAB: begin                                       // the frame's tables: byte tix arrived
        if (cnt != 13'd0) begin
          tw_d <= rd;
          if (tix >= 13'd576) begin tv_we <= 1'b1; tw_a <= tix[10:0] - 11'd576; end
          else if (tix >= 13'd256) begin ts_we <= 1'b1; tw_a <= tix[10:0] - 11'd256; end      // (256-575: rows 0-319)
          else if (tix >= 13'd112 && tix < 13'd232) begin to_we <= 1'b1; tw_a <= {4'd0, tix[6:0] - 7'd112}; end
          else if (tix < 13'd32) begin ts_we <= 1'b1; tw_a <= 11'd320 + {6'd0, tix[4:0]}; end
          case (tix)
            13'd32: wat0 <= rd;        13'd33: wat1 <= rd;
            13'd34: flat[7:0] <= rd;   13'd35: flat[15:8] <= rd;
            13'd36: far[7:0] <= rd;    13'd37: far[15:8] <= rd;
            default: ;
          endcase
        end
        if (cnt == TABN) st <= S_BAND;
        else begin cnt <= cnt + 13'd1; bus_rd(scene + 19'd512 + {6'd0, cnt}, S_TAB); end
        if (cnt == 13'd0) rf_wr(R_F16X, {24'd0, f16, 8'd0});                 // (256 f16: a scaled stamp's)
      end

      S_BAND: begin cnt <= 13'd0; wq <= 2'd0; st <= S_BANDW; end
      S_BANDW: begin                                     // its rows; and in 16ths, for a triangle's bounds
        wq <= wq + 2'd1;
        case (wq)
          2'd0: rf_wr(R_Y0, {40'd0, y0});
          2'd1: rf_wr(R_Y31, {40'd0, y0 + 8'd15});
          2'd2: rf_wr(R_YLO, {36'd0, y0, 4'd8});          // 16 Y0 + 8
          default: begin rf_wr(R_YHI, {36'd0, y0 + 8'd15, 4'd9}); st <= S_CLR; end   // 16 Y31 + 9
        endcase
      end
      S_CLR: begin                                       // the cache's tags empty; the band's RAMs to 0 unless the
        if (!clean) begin                                //   encoder left them so (it clears what it reads)
          zwe <= 1'b1; cwe <= 1'b1; waddr <= cnt[11:0]; zwd <= 16'd0; cwd <= 15'd0;
        end
        if (cnt < 13'd64) begin tag_we <= 1'b1; tag_wa <= cnt[5:0]; tag_wd <= 18'd0; end
        cnt <= cnt + 13'd1;
        if (cnt == (clean ? 13'd63 : 13'd4095)) begin clean <= 1'b1; pi <= 16'd0; pp <= cbase; pend <= 1'b0; pst <= P_MASK; st <= S_TRI; end
      end

      S_TRI:                                             // the next call (the prefetcher's), or the band's tiles
        if (pvalid) begin ti <= pidx; cnt <= 13'd1; st <= S_REST; end
        else if (pend) begin                             // (when the raster and the drainer are done too)
          if (rs == R_IDLE && ds == D_IDLE) begin eidx <= 9'd0; tr <= 1'b0; tc <= 5'd0; rr8 <= 3'd0; st <= S_ENC; end
        end
      S_REST: begin                                      // its byte cnt (1-19), a clock each
        if (cnt == 13'd1) stq <= pb[7];
        if (cnt == 13'd2) stm <= pb[4:0];
        case (cnt[4:0])
          5'd8:  ix0[7:0] <= pb;  5'd9:  ix0[15:8] <= pb;
          5'd10: ix1[7:0] <= pb;  5'd11: ix1[15:8] <= pb;
          5'd12: ix2[7:0] <= pb;  5'd13: ix2[15:8] <= pb;
          default: ;
        endcase
        if ((cnt == 13'd1) ? pb[7] : stq) case (cnt[4:0])   // a scaled stamp's record: its bytes one by one
          5'd1, 5'd2, 5'd3: rf_wr(R_FLAGS + {2'd0, cnt[6:0]} - 9'd1, {40'd0, pb});
          5'd4, 5'd6: asm_[7:0] <= pb;                   // the crown's height's low byte; its half width's
          5'd5:  rf_wr(R_SS, {32'd0, pb, asm_[7:0]});
          5'd14: rf_wr(R_W0,        {40'd0, pb});        // its lights
          5'd15: rf_wr(R_W0 + 9'd1, {40'd0, pb});
          5'd16: rf_wr(R_W0 + 9'd3, {40'd0, pb});
          5'd17: rf_wr(R_W0 + 9'd4, {40'd0, pb});
          5'd18: rf_wr(R_W0 + 9'd6, {40'd0, pb});
          5'd19: rf_wr(R_AA, {32'd0, pb, asm_[7:0]});
          default: ;
        endcase else begin
          if (cnt <= 13'd6) rf_wr(R_FLAGS + {2'd0, cnt[6:0]} - 9'd1, {40'd0, pb});
          case (cnt[4:0])
            5'd14, 5'd16, 5'd18: asm_[7:0] <= pb;        // a w's low byte
            5'd15: rf_wr(R_W0,        {{32{pb[7]}}, pb, asm_[7:0]});
            5'd17: rf_wr(R_W0 + 9'd3, {{32{pb[7]}}, pb, asm_[7:0]});
            5'd19: rf_wr(R_W0 + 9'd6, {{32{pb[7]}}, pb, asm_[7:0]});
            default: ;
          endcase
        end
        if (cnt == 13'd19) begin pvalid <= 1'b0; ck <= 2'd0; st <= stq ? S_SV0 : S_CRN0; end   // (the prefetcher goes on)
        else cnt <= cnt + 13'd1;
      end
      S_SV0: begin                                       // a stamp's point ck: its vertex into the call's own slot, no tag
        cb <= R_P0 + {4'd0, ck, 2'd0} + {5'd0, ck, 1'b0}; c_own <= 1'b1;
        vb <= 4'd0; va <= vtab + {c_ix, 3'd0} + {3'd0, c_ix};
        bus_rd(vtab + {c_ix, 3'd0} + {3'd0, c_ix}, S_VF);
      end
      S_STK: begin                                       // its master's constants
        rf_wr(R_SKH + {6'd0, cnt[2:0]}, {33'd0, st_k(stm, cnt[2:0])});
        if (cnt[2:0] == 3'd4) st <= S_GEO; else cnt <= cnt + 13'd1;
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
        if (vb == 4'd8 && stq) begin                     // a stamp's point: the next, or its constants
          if (ck == 2'd2) begin cnt <= 13'd0; st <= S_STK; end
          else begin ck <= ck + 2'd1; st <= S_SV0; end
        end else if (vb == 4'd8) begin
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
        if (g_rgo && !g_rdone) begin
          if (rs == R_IDLE) begin                        // the handover: the next becomes the current, the
            px0 <= n_px0; px1 <= n_px1; py0 <= n_py0; py1 <= n_py1;     //   raster starts, the engine goes on
            vx0 <= n_vx0; vy0 <= n_vy0; vx1 <= n_vx1; vy1 <= n_vy1; vx2 <= n_vx2; vy2 <= n_vy2;
            iz0 <= n_iz0; iz1 <= n_iz1; iz2 <= n_iz2; mw0 <= n_mw0; mw1 <= n_mw1; mw2 <= n_mw2; rdv <= n_rd;
            t_s <= n_s; t_m <= n_mm[3:0]; t_m2 <= n_mm[7:4]; t_f <= n_f; t_a <= n_a; t_pat <= n_pat;
            t_terr <= n_fl[1:0]; t_shadow <= n_fl[3:2]; t_fine <= n_fl[4]; t_mwp <= n_fl[5]; t_ap <= n_ap;
            r_pb <= passb;
            pk <= 4'd0; rs <= R_PLN; g_rdone <= 1'b1;
            if (n_fl[7]) begin                           // a scaled stamp: 16 x its corner + 8, the steps, its starts
              vx0 <= {n_vx0[19:0], 4'd8}; vy0 <= {n_vy0[19:0], 4'd8};
              a16 <= {{8{n_vy2[23]}}, n_vy2}; b16 <= {{4{n_rd[27]}}, n_rd};
              sk <= 4'd6; rs <= R_SSET;
            end
          end
        end else if (!g_busy && !g_start) st <= S_NEXT;
      S_NEXT: st <= S_TRI;
      S_ENC: begin                                       // a tile row: its offsets, then 8 pixels read
        ec <= 4'd0; st <= S_ENCRD;
      end
      S_ENCRD: begin
        // raddr_n reads pixel ec (0-7); its state arrives a clock later, its colours one more
        if (ec != 4'd0 && ec != 4'd9) begin              // pixel ec - 1 arrived: it's read, so 0 it (clear on read)
          zwe <= 1'b1; cwe <= 1'b1; waddr <= {er, tc, ec[2:0] - 3'd1}; zwd <= 16'd0; cwd <= 15'd0;
        end
        if (ec >= 4'd2) begin                            // pixel ec - 2 resolved
          eb0 <= {eb0[6:0], e_e1[0]}; eb1 <= {eb1[6:0], e_e1[1]};
          eb2 <= {eb2[6:0], e_e1[2]}; eb3 <= {eb3[6:0], e_e1[3]};
          ec0 <= {ec0[6:0], e_e3[0]}; ec1 <= {ec1[6:0], e_e3[1]};
        end
        if (ec == 4'd9) st <= S_ENCWR;
        else ec <= ec + 4'd1;
      end
      S_ENCWR: begin                                     // the row's 6 bytes into the buffer; the next row
        ebwe <= 1'b1; ebwa <= eidx; ebwd <= {eb0, eb1, eb2, eb3, ec0, ec1};
        eidx <= eidx + 9'd1;
        if (rr8 != 3'd7) begin rr8 <= rr8 + 3'd1; st <= S_ENC; end
        else begin
          rr8 <= 3'd0;
          if (tc != 5'd29) begin tc <= tc + 5'd1; st <= S_ENC; end
          else begin
            tc <= 5'd0;
            if (!tr) begin tr <= 1'b1; st <= S_ENC; end
            else begin                                   // the band's encoded: the drainer writes it out
              ds <= D_RD; didx <= 9'd0; dp <= {band, 6'd0} - {4'd0, band, 2'd0}; drr <= 3'd0;   // (its first tile: 60 x band)
              if (j != 4'd11) begin j <= j + 4'd1; st <= S_BAND; end
              else begin cnt <= 13'd0; st <= S_CG; end
            end
          end
        end
      end

      S_CG: begin                                        // the scene's CGRAM into the record: read, write
        if (cnt == 13'd512) begin cnt <= 13'd0; st <= S_FB; end
        else begin
          cnt <= cnt + 13'd1;
          if (!cnt[0]) bus_rd(scene + 19'd256 + {11'd0, cnt[8:1]}, S_CG);
          else begin
            bus_wr(slot_a + 19'd34564 + {11'd0, cnt[8:1]}, rd, S_CG);
            if (cnt[8:1] == 8'd252) cgv[7:0] <= rd;      // word 126: COLDATA; word 127's low byte: the brightness
            if (cnt[8:1] == 8'd253) cgv[15:8] <= rd;
            if (cnt[8:1] == 8'd254) cgb <= rd[3:0];
          end
        end
      end
      S_FB: begin                                        // the families' 4 bytes after V2's runs
        if (cnt == 13'd4) st <= S_DONE;
        else begin
          cnt <= cnt + 13'd1;
          bus_wr(slot_a + 19'd24576 + {17'd0, cnt[1:0]},
                 (cnt[1:0] == 2'd0) ? {3'b001, cgv[4:0]} : (cnt[1:0] == 2'd1) ? {3'b010, cgv[9:5]}
                 : (cnt[1:0] == 2'd2) ? {3'b100, cgv[14:10]} : {4'd0, cgb}, S_FB);
        end
      end

      S_DONE: if (ds == D_IDLE) begin                    // (the last band drained)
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

    // ---- the raster: a triangle's setup, then a pixel a clock, then the drain ----
    if (!on) rs <= R_IDLE;
    else case (rs)
      R_PLN: begin                                       // the planes: twelve products, step k's in qp at step k + 3
        pk <= pk + 4'd1;
        case (pk)
          4'd3:  q_hold <= qp[47:0];                     // dy2 dz1
          4'd4:  pna <= q_hold[39:0] - qp[39:0];         //   - dy1 dz2: N (exact, |N| < 2^38)
          4'd5:  q_hold <= qp[47:0];                     // dx1 dz2
          4'd6:  pnb <= q_hold[39:0] - qp[39:0];         //   - dx2 dz1
          4'd7:  q_hold <= qp[47:0];                     // dy2 dw1
          4'd8:  pqa <= q_hold[39:0] - qp[39:0];         //   - dy1 dw2
          4'd9:  q_hold <= qp[47:0];                     // dx1 dw2
          4'd10: pqb <= q_hold[39:0] - qp[39:0];         //   - dx2 dw1
          4'd11: a16 <= qp[45:14];                       // N rD >> 14
          4'd12: b16 <= qp[45:14];
          4'd13: ma16 <= qp[45:14];
          default: ;
        endcase
        if (pk == 4'd0) bl_r <= blen({12'd0, rdv});                    // (rD > 0)
        if (pk == 4'd9 || pk == 4'd11) bl_n <= blen(bl_in[39] ? ~bl_in : bl_in);
        if (pk == 4'd10) p_ovf <= q_ovf;                               // the first slope's
        if (pk == 4'd12) p_ovf <= p_ovf | q_ovf;                       // the second's
        if (pk == 4'd14) begin
          mb16 <= qp[45:14]; sk <= 4'd0; rs <= R_SET;
          if (t_mwp && p_ovf) begin t_mwp <= 1'b0; t_f <= {4'd0, f_slv}; end   // a sliver: no plane
        end
      end
      R_SET: begin                                       // ten products: step k's is in pr at step k + 3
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
          x <= px0; y <= ya;
          rs <= R_RAST;
        end
      end

      R_RAST: begin                                      // a pixel a clock
        s1_v  <= r_pb ? ins : (ins & ~see & ~acut);
        s1_b  <= r_pb;
        s1_cr <= (t_shadow == 2'd2);
        s1_a  <= {rrow, x};
        s1_iz <= izc;
        s1_sh <= t_shadow;
        s1_c  <= {mat, t_s[5:0], t_terr, t_fine, 2'b00};
        s1_hi <= hi; s1_lo <= lo;
        if (x == px1) begin
          if (y == yb) rs <= R_DRAIN;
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
      R_DRAIN: rs <= R_IDLE;                             // (stage 2 lands this clock)

      R_SSET: begin                                      // a stamp's starts: steps 6 and 7's products (in pr three on), 16ths
        sk <= sk + 4'd1;
        if (sk == 4'd9) sU0 <= pr[25:4];                 // the step across x (px0 - its first column)
        if (sk == 4'd10) begin
          sV <= pr[25:4];                                // the step down x (ya - its first row)
          xr <= px0; yr <= ya; sdy <= {10'd0, ya} - vy0[21:4];
          rs <= R_SROW;
        end
      end
      R_SROW: begin sU <= sU0; srb <= s_off + {4'd0, s_tvw}; rs <= R_SR; end   // the row's texels
      R_SR: begin                                        // (xr, yr): its texel read; (x, y) two clocks on
        x1 <= xr; y1 <= yr; v1 <= 1'b1;
        si1 <= (sdy < {10'd0, iz1[7:0]});
        tk1 <= (sdy >= {11'd0, iz1[7:1]}) && ($signed({16'd0, xr}) >= vx1) && ($signed({16'd0, xr}) <= vx2)
               && ($signed({16'd0, yr}) <= vy1);
        if (xr == px1) begin
          if (yr == yb) rs <= R_SFL;
          else begin yr <= yr + 8'd1; xr <= px0; sV <= sV + b16[21:0]; sdy <= sdy + 18'd1; rs <= R_SROW; end
        end else begin xr <= xr + 8'd1; sU <= sU + a16[21:0]; end
      end
      R_SFL: rs <= R_SFL2;                               // (the last pixel to (x, y)
      R_SFL2: rs <= R_DRAIN;                             //  and its stage 1)

      default: ;
    endcase
    if (sx_v) begin                                      // a stamp's pixel, stage 1: a face, the trunk, or clear
      s1_v  <= (s_tex != 3'd0) | s_trk;
      s1_b  <= 1'b0; s1_cr <= 1'b0; s1_sh <= 2'd0;
      s1_a  <= {rrow, x};
      s1_iz <= iz0;
      s1_c  <= {s_trk ? 4'd9 : 4'd7, s_lt, 2'd2, 1'b0, 2'b00};
    end

    // ---- the drainer: a band's buffered rows into the slot, 6 bytes each, through the shared port ----
    if (!on) begin ds <= D_IDLE; d_req <= 1'b0; end
    else case (ds)
      D_RD: ds <= D_LAT;                                 // (dq is the word at didx a clock on)
      D_LAT: begin dword <= dq; do1 <= do1_n; do3 <= do3_n; dw <= 3'd0; ds <= D_WR; end
      D_WR:
        if (d_ack) begin                                 // a byte written: the next, or the next row
          d_req <= 1'b0;
          if (dw != 3'd5) dw <= dw + 3'd1;
          else begin
            didx <= didx + 9'd1;
            if (drr == 3'd7) begin drr <= 3'd0; dp <= dp + 10'd1; end else drr <= drr + 3'd1;
            ds <= (didx == 9'd479) ? D_IDLE : D_RD;
          end
        end else if (!d_req) begin
          d_req <= 1'b1;
          case (dw)
            3'd0: begin d_a <= slot_a + {3'd0, do1} + {15'd0, drr, 1'b0};          d_d <= dword[47:40]; end
            3'd1: begin d_a <= slot_a + {3'd0, do1} + {15'd0, drr, 1'b1};          d_d <= dword[39:32]; end
            3'd2: begin d_a <= slot_a + {3'd0, do1} + 19'd16 + {15'd0, drr, 1'b0}; d_d <= dword[31:24]; end
            3'd3: begin d_a <= slot_a + {3'd0, do1} + 19'd16 + {15'd0, drr, 1'b1}; d_d <= dword[23:16]; end
            3'd4: begin d_a <= slot_a + {3'd0, do3} + {15'd0, drr, 1'b0};          d_d <= dword[15:8]; end
            default: begin d_a <= slot_a + {3'd0, do3} + {15'd0, drr, 1'b1};       d_d <= dword[7:0]; end
          endcase
        end
      default: ;
    endcase

    // ---- the prefetcher: the next call in the band into pbuf while the engine works ----
    if (!on) begin pst <= P_OFF; pvalid <= 1'b0; p_req <= 1'b0; end
    else case (pst)
      P_MASK:                                            // a call's band byte: in the band, or the next
        if (pi == nd + ns) begin pend <= 1'b1; pst <= P_OFF; end
        else if (p_ack) begin
          p_req <= 1'b0;
          if (!nomask && !p_rd[band[2:0]]) begin pi <= pi + 16'd1; pp <= pp + CALL; end
          else begin pcnt <= 5'd1; pst <= P_BYTES; end
        end else if (!p_req) begin p_req <= 1'b1; p_a <= band[3] ? pp + 19'd7 : pp; end   // (bands 8-11: byte 7)
      P_BYTES:                                           // its bytes 1-19
        if (p_ack) begin
          p_req <= 1'b0; pbuf[pcnt] <= p_rd;
          if (pcnt == 5'd19) begin pvalid <= 1'b1; pidx <= pi; pi <= pi + 16'd1; pp <= pp + CALL; pst <= P_HOLD; end
          else pcnt <= pcnt + 5'd1;
        end else if (!p_req) begin p_req <= 1'b1; p_a <= pp + {14'd0, pcnt}; end
      P_HOLD: if (!pvalid) pst <= P_MASK;                // the reader has it: the next
      default: ;
    endcase
  end

endmodule
