`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_walk.v -- the front end's tree walk (emu/r3d_front.h: r3f_vismap, r3f_treewalk, r3f_treefill).
//  Once a frame it walks the image's tree of tiles and leaves the frame's map: per tile of the window, its state
//  (bits 1:0: 0 off the screen, 1 across its edge, 2 wholly on it), bit 2 it has baked pieces, bit 3 a low wood's
//  body. Map index: (tz - vz0) * gw + (tx - vx0).
//
//  The tree: level k holds (nt >> k)^2 nodes of 2^k tiles a side, 4 bytes each: lo, hi (heights), flags (bit 0
//  pines, bit 1 pieces, bit 2 body), rc (the reach past the square: rc * 256 in 256ths of a cell). The world goes
//  round: the node at (ax, az) is ((az >> k) & (n-1)) * n + ((ax >> k) & (n-1)), n = nt >> k (r3f_node).
//
//  Per node: its sphere comes from the geometry engine (program at sph_entry; the frame's 24 constants at 448..471,
//  the node's seven words at 128..134, its state out as field O_F). A leaf is a tile. A large tile (level KB,
//  4 x 4 tiles: the world's tf / t) that is far (the setup unit's query over its sixteen tiles) is drawn whole.
//  Pines under a node (D16) raise and lower its heights and reach.
//
//  Widths: the window's cells are 13 bits signed and its tiles 10 (the window is worked serially here, twelve candidates; hx_3d_window.v is the combinational form); the tile coordinates of the
//  walk are 10 bits signed (the window and the nodes' origins: |tile| < 512), its map index 7 x 7 bits.
//
//  Use: the caller loads the frame's constants with kc_wr (idle), runs the setup unit for the frame (its done),
//  then start. The gather and ring values must hold until done. The engine and the setup unit belong to the walk
//  while busy. The walk's words (RF 128..134, 448..471) lie in the RF region the raster's call programs use
//  (RF 128..511): the walk runs in its own phase, and that region is loaded again after it.
//
//  Timing: the node address and the map index are each two registered stages; a request waits one clock
//  for its address (the 'pre' clock). The standalone walk closes 96 MHz at all three corners.
//  Image port: img_req holds from the request until img_ack, which must be a one-clock pulse answering it;
//  img_data is valid with it.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_walk (
  input                     clk,
  input                     start,
  input  signed [12:0]      gx, gz, far, cx, cz,      // the frame's gather centre, the far reach, the ring centre (cells)
  input         [15:0]      loop16,                   // the pines' reach, 16ths of a cell (< 16384)
  input                     d16,                      // the frame has pines
  input  signed [15:0]      h1,                       // the frame's H[1]
  input         [3:0]       nlog,                     // log2 of the world's tiles a side (128: 7)
  input         [23:0]      img_base,                 // the tree's place in the image
  input         [23:0]      rel0, rel1, rel2, rel3, rel4,   // the tree's levels, from its start
  input                     kc_wr,                    // the frame's constants (idle only)
  input         [4:0]       kc_idx,
  input         [47:0]      kc_val,
  output reg                busy = 1'b0,
  output reg                done = 1'b0,
  output reg signed [9:0]   vx0 = 10'sd0, vz0 = 10'sd0,   // the window the map covers (tiles)
  output reg        [6:0]   gw = 7'd0, gh = 7'd0,
  output reg                img_req = 1'b0,           // the image's byte port: request, address, ack, data
  output reg        [23:0]  img_addr = 24'd0,
  input                     img_ack,
  input             [7:0]   img_data,
  output reg                g_start = 1'b0,           // the second engine
  input             [9:0]   sph_entry,        // the sphere's entry in the geometry engine's microcode (G_ENTRY_SPH)
  input                     g_busy,
  output reg                x_we = 1'b0,              // its RF writes (idle only)
  output reg        [8:0]   x_wa = 9'd0,
  output reg       [47:0]   x_wd = 48'd0,
  input                     o_we,                     // its outputs
  input             [4:0]   o_f,
  input            [47:0]   o_d,
  output reg                q_req = 1'b0,             // the setup unit's far query
  output reg signed [15:0]  q_tx = 16'sd0, q_tz = 16'sd0,
  output reg                q_big = 1'b0,
  input                     q_valid,
  input                     q_far,
  input             [12:0]  m_rd_addr,                // the map, read back
  output reg        [3:0]   m_rd = 4'd0
);

  localparam [8:0] SPH_NB = 9'd128, SPH_CB = 9'd448;  // the node's words and the constants in the engine's RF
  localparam [4:0] O_F    = 5'd18;                    // the field the sphere's state goes out on
  localparam [2:0] KB     = 3'd2;                     // the large tile's level: log2 of the world's tf / t (4 x 4 tiles)

  // ---- the window, worked serially (r3f_vismap's bounds in tiles: the base reach rounded out to large tiles, the
  //      pines, the bodies; all inclusive). Twelve candidates, one a clock: a sum of two cell values, its tile, a min
  //      (the lower edges) or a max (the upper) into the edge. The edges are the walk's registers below; the
  //      combinational bounds are hx_3d_window.v (the same, larger and slower) ----
  reg signed [9:0]  tx0 = 10'sd0, tx1 = 10'sd0, tz0 = 10'sd0, tz1 = 10'sd0;
  reg        [6:0]  gwr = 7'd0;                       // the window's width, tiles
  reg signed [12:0] far16 = 13'sd0;                   // far + 16: the base reach's margin, one tile
  reg        [3:0]  ws = 4'd0;                        // the candidate being worked (0..11)
  wire signed [12:0] rr13 = $signed({3'd0, loop16[13:4]});
  // candidate k: 0 gx - far16 (tx0, base), 1 gx + far16 (tx1, base), 2 gz - far (tz0), 3 gz + far (tz1),
  //   4 cx - far (tx0, bodies), 5 cx + far (tx1), 6 cz - far (tz0), 7 cz + far (tz1),
  //   8 cx - rr (tx0, pines), 9 cx + rr (tx1), 10 cz - rr (tz0), 11 cz + rr (tz1)
  wire signed [12:0] wA = (ws < 4'd2) ? gx : (ws < 4'd4) ? gz : (ws[1] ? cz : cx);
  wire signed [12:0] wB = (ws < 4'd2) ? far16 : (ws < 4'd8) ? far : rr13;
  wire signed [12:0] wsum = ws[0] ? wA + wB : wA - wB;      // (even k subtract)
  // the sum is registered, and its edge updated a clock later (wsd: its candidate, wv: it is one)
  reg signed [12:0] wsr = 13'sd0;
  reg        [3:0]  wsd = 4'd0;
  reg               wv = 1'b0;
  wire signed [9:0]  wt = $signed(wsr[12:4]);                // the tile (a cell sum's bits 12..4)
  wire signed [9:0]  wc = (wsd < 4'd4) ? (wsd[0] ? (wt | 10'sd3) : (wt & ~10'sd3)) : wt;   // large tiles: whole

  // ---- the node's index within its level (the world goes round): stage 1 of the address, registered ----
  function [13:0] nidx;
    input [2:0]         k;
    input signed [9:0]  x, z;
    input [3:0]         nl;
    reg   [3:0]         sh;
    reg   [9:0]         mask, xi, zi;
    begin
      sh   = nl - {1'b0, k};
      mask = ~(10'h3FF << sh);                      // 2^sh - 1 as a mask, no subtract
      xi   = (x >>> k) & mask;
      zi   = (z >>> k) & mask;
      nidx = ({4'd0, zi} << sh) | {4'd0, xi};       // xi < 2^sh: the parts don't overlap, so an OR
    end
  endfunction

  // ---- the walk's state ----
  localparam S_IDLE = 4'd0, S_CLR = 4'd1, S_TOP = 4'd2, S_VISIT = 4'd3, S_RDN = 4'd4, S_DEC = 4'd5,
             S_SPHW = 4'd6, S_SPHR = 4'd7, S_SPHW2 = 4'd8, S_AFTER = 4'd9, S_QWT = 4'd10, S_FILLRD = 4'd11,
             S_RET = 4'd12, S_TOPN = 4'd13, S_DONE = 4'd14, S_WIN = 5'd15, S_WD = 5'd16, S_WA = 5'd17;
  reg [4:0]          st = S_IDLE;
  reg [2:0]          cur_k = 3'd0;                    // the node being visited: its level, its origin (tiles), its in-flag
  reg signed [9:0]   cur_ax = 10'sd0, cur_az = 10'sd0;
  reg                cur_in = 1'b0;
  reg signed [9:0]   pax [0:4];                       // each level's node on the way down: its origin,
  reg signed [9:0]   paz [0:4];
  reg        [1:0]   pst [0:4];                       //   its state,
  reg        [1:0]   pc [0:4];                        //   the child it is on (0 to 3)
  reg        [2:0]   rl = 3'd0;                       // the level whose child has just finished (5: the top)
  reg        [1:0]   rb = 2'd0;                       // the node's byte being read
  reg        [7:0]   nb0 = 8'd0, nb1 = 8'd0, nb2 = 8'd0, nb3 = 8'd0;
  reg signed [15:0]  lo_r = 16'sd0, hi_r = 16'sd0;
  reg        [17:0]  mrg_r = 18'd0;
  reg        [1:0]   st_c = 2'd0;                     // the node's state
  reg        [2:0]   sw = 3'd0;                       // the sphere's word
  reg        [3:0]   ft = 4'd0;                       // the fill's tile (of a 4 x 4 large tile)
  reg                fs2 = 1'b0;                      // the fill is a large node
  reg signed [9:0]   topax = 10'sd0, topaz = 10'sd0;
  reg        [12:0]  cl = 13'd0;                      // the map's clear
  reg                seen = 1'b0;                     // the engine has been seen busy
  reg                we_map = 1'b0;
  reg        [12:0]  addr_map = 13'd0;
  reg        [3:0]   wd_map = 4'd0;
  reg        [3:0]   mem [0:6143];                    // the map: up to 6144 tiles (72 x 72 and their room)

  always @(posedge clk) begin
    wsr <= wsum;
    wsd <= ws;
    wv  <= (st == S_WIN);
  end
  always @(posedge clk) begin                     // one write port, one synchronous read port: block RAM
    if (we_map) mem[addr_map] <= wd_map;
    m_rd <= mem[m_rd_addr];
  end

  // ---- the node's level, its tile's reach, its window tests (tiles: 10 bits signed) ----
  reg [23:0] rel_cur;
  always @(*) begin
    case (cur_k)
      3'd0:    rel_cur = rel0;
      3'd1:    rel_cur = rel1;
      3'd2:    rel_cur = rel2;
      3'd3:    rel_cur = rel3;
      default: rel_cur = rel4;
    endcase
  end
  wire signed [9:0] s10    = 10'sd1 <<< cur_k;        // the node's side, tiles
  wire               overlap = !((cur_ax + s10 <= tx0) || (cur_az + s10 <= tz0) || (cur_ax > tx1) || (cur_az > tz1));
  wire signed [9:0]  fx    = cur_ax + $signed({8'd0, (fs2 ? ft[1:0] : 2'd0)});
  wire signed [9:0]  fz    = cur_az + $signed({8'd0, (fs2 ? ft[3:2] : 2'd0)});
  wire               infill = (fx >= tx0) && (fx <= tx1) && (fz >= tz0) && (fz <= tz1);
  wire        [6:0]  rxw   = fx - tx0;                // the tile's place in the window (0..127)
  wire        [6:0]  rzw   = fz - tz0;
  // the map index, 7 x 7 bits, in two registered stages (the tile's inputs are steady for two clocks before
  // its write: the request comes a clock after them, and the ack after that)
  reg         [6:0]  rx_r = 7'd0, rz_r = 7'd0;        // stage 1: the tile's place in the window
  reg         [12:0] mi_r = 13'd0;                    // stage 2: the map index
  always @(posedge clk) begin
    rx_r <= rxw;
    rz_r <= rzw;
    mi_r <= rz_r * gwr + rx_r;
  end
  wire               fill_last = fs2 ? (ft == 4'd15) : 1'b1;

  // ---- the image's address, one unit for both reads: a node's byte (its level, origin, the tree's level, the
  //      byte within the node), or a tile's level-0 flags byte (offset 2) when filling ----
  reg                fill_st = 1'b0;                  // the state is S_FILLRD (set and cleared with it: a register)
  wire               a_fill = fill_st;
  // a fill is level 0, so its index is the tile's two low 7-bit coordinates (no shift, no adder)
  wire        [13:0] a_idx  = a_fill ? {fz[6:0], fx[6:0]} : nidx(cur_k, cur_ax, cur_az, nlog);
  wire        [23:0] a_rel  = a_fill ? rel0 : rel_cur;
  wire        [1:0]  a_off  = a_fill ? 2'd2 : rb;
  // stage 1 registers the index, the relative base and the byte offset of this clock's inputs; stage 2 (a_addr)
  // adds the tree's base: a request takes the address one clock after its inputs settle (the 'pre' clock)
  reg         [13:0] a_idx_r = 14'd0;
  reg         [23:0] a_rel_r = 24'd0;
  reg         [1:0]  a_off_r = 2'd0;
  always @(posedge clk) begin
    a_idx_r <= a_idx;
    a_rel_r <= a_rel;
    a_off_r <= a_off;
  end
  wire        [23:0] a_addr = img_base + a_rel_r + ({10'd0, a_idx_r} << 2) + {22'd0, a_off_r};
  reg                pre = 1'b0;                  // the address's stage 1 has taken this request's inputs

  // ---- the node's heights and reach, with pines (r3f_treewalk) ----
  wire               pine  = d16 & nb2[0];
  wire signed [15:0] lo_adj = $signed({8'd0, nb0}) - 16'sd24;
  reg  signed [31:0] hadd  = 32'sd0;                  // (3 H1 + 1) / 2 + 2: the frame's, registered at start
  wire signed [31:0] hsum  = $signed({24'd0, nb1}) + hadd;
  wire        [17:0] mrg0  = {2'd0, nb3, 8'd0};

  // ---- the sphere's words: the node's box in 256ths of a cell, its heights, its reach. Every word fits 24 bits
  //      signed (a tile is 4096 in 256ths: |tile| < 512 gives 2^21; a height 16 bits; 2 * mrg + 10 < 2^17), and the
  //      engine's 48-bit word is its sign extension ----
  wire signed [10:0] axs = cur_ax + s10;              // the node's far edge, tiles
  wire signed [10:0] azs = cur_az + s10;
  reg  signed [23:0] sph24;
  always @(*) begin
    case (sw)
      3'd0:    sph24 = {{2{cur_ax[9]}}, cur_ax, 12'd0};   // x * 4096: a shift
      3'd1:    sph24 = {{1{axs[10]}}, axs, 12'd0};
      3'd2:    sph24 = {{2{cur_az[9]}}, cur_az, 12'd0};
      3'd3:    sph24 = {{1{azs[10]}}, azs, 12'd0};
      3'd4:    sph24 = {{8{lo_r[15]}}, lo_r};
      3'd5:    sph24 = {{8{hi_r[15]}}, hi_r};
      // 2 * mrg + 10 as an OR: mrg is 256 * rc or 320 (both multiples of 64), so 2 * mrg has bits 0..6 clear
      default: sph24 = {5'd0, mrg_r, 1'b0} | 24'd10;
    endcase
  end

  always @(posedge clk) begin
    done    <= 1'b0;
    g_start <= 1'b0;
    q_req   <= 1'b0;
    we_map  <= 1'b0;
    x_we    <= 1'b0;
    // the candidate's edge: the lower edges by min, the upper by max (a pines candidate only with pines)
    if (wv && !(wsd >= 4'd8 && !d16)) begin
      if (!wsd[0]) begin
        if (wsd[1]) begin if (wc < tz0) tz0 <= wc; end
        else begin if (wc < tx0) tx0 <= wc; end
      end else begin
        if (wsd[1]) begin if (wc > tz1) tz1 <= wc; end
        else begin if (wc > tx1) tx1 <= wc; end
      end
    end
    case (st)
      S_IDLE: begin
        if (kc_wr) begin
          x_we <= 1'b1; x_wa <= SPH_CB + {4'd0, kc_idx}; x_wd <= kc_val;
        end
        if (start) begin
          tx0 <= 10'sd511; tz0 <= 10'sd511; tx1 <= -10'sd512; tz1 <= -10'sd512;
          far16 <= far + 13'sd16; ws <= 4'd0;
          hadd <= ((3 * h1 + 32'sd1) >>> 1) + 32'sd2;
          busy <= 1'b1; cl <= 13'd0; st <= S_WIN;
        end
      end
      S_WIN: begin                                    // candidate ws: its sum is registered this clock
        ws <= ws + 4'd1;
        if (ws == 4'd11) st <= S_WA;
      end
      S_WA: st <= S_WD;                               // the last candidate's edge
      S_WD: begin                                     // the window's origin and size
        vx0 <= tx0; vz0 <= tz0;
        gw <= tx1 - tx0 + 10'sd1; gh <= tz1 - tz0 + 10'sd1; gwr <= tx1 - tx0 + 10'sd1;
        st <= S_CLR;
      end
      S_CLR: begin                                    // the whole map cleared (6144 cells: the window's are all it reads)
        we_map <= 1'b1; addr_map <= cl; wd_map <= 4'd0;
        cl <= cl + 13'd1;
        if (cl == 13'd6143) st <= S_TOP;
      end
      S_TOP: begin                                    // the first top node: 16 tiles a side, at the window's corner
        topax <= tx0 & ~10'sd15; topaz <= tz0 & ~10'sd15;
        cur_k <= 3'd4; cur_ax <= tx0 & ~10'sd15; cur_az <= tz0 & ~10'sd15; cur_in <= 1'b0;
        st <= S_VISIT;
      end
      S_VISIT: begin
        if (!overlap) begin                           // none of its tiles in the window
          rl <= cur_k + 3'd1; st <= S_RET;
        end else if (cur_in) begin                    // inside a node wholly on the screen: no sphere
          st_c <= 2'd2; st <= S_AFTER;
        end else begin
          rb <= 2'd0; st <= S_RDN;
        end
      end
      S_RDN: begin                                    // the node's four bytes: lo, hi, flags, rc
        if (!img_req) begin
          if (!pre) pre <= 1'b1;
          else begin
            pre <= 1'b0; img_req <= 1'b1; img_addr <= a_addr;
          end
        end else if (img_ack) begin
          img_req <= 1'b0;
          case (rb)
            2'd0:    nb0 <= img_data;
            2'd1:    nb1 <= img_data;
            2'd2:    nb2 <= img_data;
            default: nb3 <= img_data;
          endcase
          if (rb == 2'd3) st <= S_DEC;
          else rb <= rb + 2'd1;
        end
      end
      S_DEC: begin                                    // its heights and reach (the specification's pines rule)
        lo_r  <= pine ? (lo_adj[15] ? 16'sd0 : lo_adj) : $signed({8'd0, nb0});
        hi_r  <= pine ? ((hsum > 32'sd255) ? 16'sd255 : hsum[15:0]) : $signed({8'd0, nb1});
        mrg_r <= (pine && (mrg0 < 18'd320)) ? 18'd320 : mrg0;
        sw    <= 3'd0; st <= S_SPHW;
      end
      S_SPHW: begin                                   // the sphere's seven words, one a clock (the engine is idle)
        x_we <= 1'b1; x_wa <= SPH_NB + {6'd0, sw}; x_wd <= {{24{sph24[23]}}, sph24};
        sw   <= sw + 3'd1;
        if (sw == 3'd6) st <= S_SPHR;
      end
      S_SPHR: begin
        if (!g_busy) begin
          g_start <= 1'b1; seen <= 1'b0; st <= S_SPHW2;
        end
      end
      S_SPHW2: begin                                  // the engine runs; its state comes out as field O_F
        if (g_busy) seen <= 1'b1;
        if (o_we && (o_f == O_F)) st_c <= o_d[1:0];
        if (seen && !g_busy) st <= S_AFTER;
      end
      S_AFTER: begin
        if (st_c == 2'd0) begin                       // off the screen: nothing under it
          rl <= cur_k + 3'd1; st <= S_RET;
        end else if (cur_k == 3'd0) begin             // a tile
          ft <= 4'd0; fs2 <= 1'b0; st <= S_FILLRD; fill_st <= 1'b1;
        end else if (cur_k == KB) begin              // a large tile: is it far?
          q_req <= 1'b1; q_tx <= cur_ax; q_tz <= cur_az; q_big <= 1'b1; st <= S_QWT;
        end else begin                                // descend: the first child
          pax[cur_k] <= cur_ax; paz[cur_k] <= cur_az; pst[cur_k] <= st_c; pc[cur_k] <= 2'd0;
          cur_k <= cur_k - 3'd1; cur_in <= (st_c == 2'd2); st <= S_VISIT;
        end
      end
      S_QWT: begin
        if (q_valid) begin
          if (q_far) begin                            // drawn whole
            ft <= 4'd0; fs2 <= 1'b1; st <= S_FILLRD; fill_st <= 1'b1;
          end else begin                              // its four tiles
            pax[KB] <= cur_ax; paz[KB] <= cur_az; pst[KB] <= st_c; pc[KB] <= 2'd0;
            cur_k <= KB - 3'd1; cur_in <= (st_c == 2'd2); st <= S_VISIT;
          end
        end
      end
      S_FILLRD: begin                                 // a tile's map byte: its state, its level-0 flags
        if (!infill) begin
          if (fill_last) begin rl <= cur_k + 3'd1; st <= S_RET; fill_st <= 1'b0; end
          else ft <= ft + 4'd1;
        end else if (!img_req) begin
          if (!pre) pre <= 1'b1;
          else begin
            pre <= 1'b0; img_req <= 1'b1; img_addr <= a_addr;
          end
        end else if (img_ack) begin
          img_req <= 1'b0;
          we_map  <= 1'b1; addr_map <= mi_r;
          wd_map  <= st_c | (img_data[1] ? 4'd4 : 4'd0) | (img_data[2] ? 4'd8 : 4'd0);
          if (fill_last) begin rl <= cur_k + 3'd1; st <= S_RET; fill_st <= 1'b0; end
          else ft <= ft + 4'd1;
        end
      end
      S_RET: begin                                    // back up: the next child of the level above
        if (rl == 3'd5) st <= S_TOPN;
        else if (pc[rl] != 2'd3) begin
          pc[rl]  <= pc[rl] + 2'd1;
          cur_k   <= rl - 3'd1;
          cur_ax  <= pax[rl] + ((((pc[rl] + 2'd1) & 2'd1) != 2'd0) ? (10'sd1 <<< (rl - 3'd1)) : 10'sd0);
          cur_az  <= paz[rl] + ((((pc[rl] + 2'd1) >> 1) != 2'd0) ? (10'sd1 <<< (rl - 3'd1)) : 10'sd0);
          cur_in  <= (pst[rl] == 2'd2);
          st      <= S_VISIT;
        end else begin
          rl <= rl + 3'd1;
        end
      end
      S_TOPN: begin                                   // the next top node: along the row, then down
        if (topax + 10'sd16 <= tx1) begin
          topax <= topax + 10'sd16;
          cur_k <= 3'd4; cur_ax <= topax + 10'sd16; cur_az <= topaz; cur_in <= 1'b0; st <= S_VISIT;
        end else if (topaz + 10'sd16 <= tz1) begin
          topax <= tx0 & ~10'sd15; topaz <= topaz + 10'sd16;
          cur_k <= 3'd4; cur_ax <= tx0 & ~10'sd15; cur_az <= topaz + 10'sd16; cur_in <= 1'b0; st <= S_VISIT;
        end else begin
          st <= S_DONE;
        end
      end
      S_DONE: begin
        busy <= 1'b0; done <= 1'b1; st <= S_IDLE;
      end
      default: st <= S_IDLE;
    endcase
  end

endmodule
