`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_setup.v -- the front end's per-frame setup (emu/r3d_front.h: r3f_levels, r3f_level, r3f_bigfar):
//  the three distance levels' thresholds (rt8, hi8, lo8: whole square roots) and their slopes (rw: a division),
//  once a frame; then, on request, a tile's level (0 to 3: the ground's detail) or whether its 2 x 2 large tile
//  is far (all four at level 3). A tile is 16 cells; its centre is (16 tx + 8) x 256 in 256ths of a cell.
//
//  Limits (the frame's values): |alt8| < 2^19 (about 2000 cells up), R0..R2 < 2^11 cells, |ux8|, |uz8| < 2^23
//  (the world's 2048 cells is 2^19), |tx|, |tz| < 2^11. The squares (of the altitude, the radii, the edges) are
//  40 bits; the thresholds 24. Exact integers throughout: the square root is the digit-by-digit (floor), the
//  division restoring.
//
//  start (idle): latches the frame; done pulses when rt, hi, lo and rw are stored (about 90 clocks a level).
//  query (idle, after done): qreq with qtx, qtz and qbig (0: the level; 1: the large tile's far test) gives
//  qvalid after 2 clocks (level) or about 80 (far: sixteen tiles in turn, a large tile being 4 x 4 tiles),
//  with qlevel or qfar.
//
//  One state machine runs the frame and the queries, the square root and the division are its states (one step a
//  clock), so every register has one driver.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_setup (
  input                clk,
  input                start,
  input  signed [23:0] alt_in,
  input         [15:0] r0_in, r1_in, r2_in,        // R[L]: the level's radius, cells
  input         [15:0] w0_in, w1_in, w2_in,        // W[L]: its width, cells
  input  signed [23:0] ux_in, uz_in,               // the ring's centre, 1/256 cell
  output reg           busy = 1'b0,
  output reg           done = 1'b0,
  output reg  signed [23:0] rt0 = 24'sd0, rt1 = 24'sd0, rt2 = 24'sd0,    // rt8 for L = 0, 1, 2
  output reg  signed [23:0] hi0 = 24'sd0, hi1 = 24'sd0, hi2 = 24'sd0,    // hi8
  output reg  signed [23:0] lo0 = 24'sd0, lo1 = 24'sd0, lo2 = 24'sd0,    // lo8
  output reg         [24:0] rw0 = 25'd0, rw1 = 25'd0, rw2 = 25'd0,       // 2^24 / (hi8 - lo8)
  input                qreq,
  input  signed [15:0] qtx, qtz,                   // a tile (16-cell tiles)
  input                qbig,                       // 0: its level; 1: whether its 2 x 2 large tile is far
  output reg           qvalid = 1'b0,
  output reg     [1:0] qlevel = 2'd0,
  output reg           qfar = 1'b0
);

  // ---- the frame's inputs, latched at start ----------------------------------
  reg signed [23:0] alt = 24'sd0, ux = 24'sd0, uz = 24'sd0;
  reg        [15:0] rr0 = 16'd0, rr1 = 16'd0, rr2 = 16'd0, ww0 = 16'd0, ww1 = 16'd0, ww2 = 16'd0;
  reg  signed [39:0] a2r = 40'sd0;                 // the altitude squared (40 bits), once a frame (|alt8| < 2^17)

  // ---- the level's arguments, from the level being worked (lv) ----
  reg  [1:0] lv = 2'd0;
  wire [15:0] rsel = (lv == 2'd0) ? rr0 : (lv == 2'd1) ? rr1 : rr2;
  wire [15:0] wsel = (lv == 2'd0) ? ww0 : (lv == 2'd1) ? ww1 : ww2;
  // the radii, registered: r8 = R * 256, hi = r8 - t/2 * 256 (2048), low = hi - W * 256 (radii under 512 cells)
  reg signed [17:0] r8r = 18'sd0, hir = 18'sd0, lowr = 18'sd0;

  // ---- the square root: floor(sqrt(x)), digit by digit, one pair of bits a clock ----
  reg  [39:0] sq_x = 40'd0, sq_rem = 40'd0, sq_res = 40'd0;
  reg  [23:0] sq_out = 24'd0;
  reg  [39:0] sqa = 40'd0;                         // the argument to take the root of
  reg   [5:0] sq_i = 6'd0;
  wire [39:0] sq_trial    = {sq_res[37:0], 2'b01};
  wire [39:0] sq_rem2     = {sq_rem[37:0], sq_x[39:38]};
  wire        sq_bit      = (sq_rem2 >= sq_trial);
  wire [39:0] sq_res_next = {sq_res[38:0], sq_bit};

  // ---- the division: 2^24 / d, restoring, one bit a clock (the numerator's one bit first) ----
  reg  [23:0] dv_d = 24'd0;
  reg  [24:0] dv_q = 25'd0;
  reg  [24:0] dv_rem = 25'd0;
  reg   [4:0] dv_i = 5'd0;
  wire [25:0] dv_rem2   = {dv_rem, (dv_i == 5'd0) ? 1'b1 : 1'b0};
  wire        dv_bit    = (dv_rem2 >= {2'b00, dv_d});
  wire [24:0] dv_q_next = {dv_q[23:0], dv_bit};

  // ---- the level datapath (the tile's distance, against the thresholds) ----
  reg  signed [23:0] qx8 = 24'sd0, qz8 = 24'sd0;   // the tile's centre, 1/256 cell
  reg  signed [24:0] qdx = 25'sd0, qdz = 25'sd0;   // the distances from the ring's centre
  reg         [24:0] qd = 25'd0;                   // the larger of the two, as the specification's d8
  reg  [1:0]  qlv = 2'd0;                          // the level that qd gives
  reg  [3:0]  qk = 4'd0;                           // the large tile's corner, 0 to 15 (4 x 4 tiles: tf / t = 4)
  reg         qall = 1'b1;                         // the sixteen so far all at level 3
  reg  [1:0]  qmode = 2'd0;                        // 0: the level alone; 1: the large tile's far test
  reg signed [15:0] qbx = 16'sd0, qbz = 16'sd0;    // the tile being asked about (the far test's corner)

  // ---- the frame's sequence and the query's ----
  localparam S_IDLE = 4'd0, S_LV = 4'd1, S_SQ0 = 4'd2, S_SQ = 4'd3, S_RT = 4'd4, S_HI = 4'd5, S_LO = 4'd6,
             S_DV = 4'd7, S_NEXT = 4'd8, S_A2 = 4'd9, S_L0 = 4'd10, S_L1 = 4'd11, S_LVB = 4'd12, S_RTB = 4'd13, S_HIB = 4'd14;
  localparam Q_IDLE = 3'd0, Q_CEN = 3'd1, Q_DIST = 3'd2, Q_LEV = 3'd3, Q_NEXT = 3'd4, Q_END = 3'd5;
  reg  [3:0] st = S_IDLE;
  reg  [3:0] ret = S_IDLE;                         // where a root goes when it is done
  reg signed [23:0] hi8v = 24'sd0;
  reg  [2:0] qs = Q_IDLE;

  always @(posedge clk) begin
    done <= 1'b0;
    qvalid <= 1'b0;
    case (st)
      S_IDLE: if (start) begin
        alt <= alt_in; ux <= ux_in; uz <= uz_in;
        rr0 <= r0_in; rr1 <= r1_in; rr2 <= r2_in; ww0 <= w0_in; ww1 <= w1_in; ww2 <= w2_in;
        busy <= 1'b1; lv <= 2'd0; st <= S_A2;
      end
      S_LV: begin                                  // the level's first root: rt
        sqa <= r8r * r8r; st <= S_LVB;
      end
      S_A2: begin                                  // the altitude squared, once a frame
        a2r <= alt * alt; st <= S_L0;
      end
      S_L0: begin                                  // the level's radii: R * 256, hi = R * 256 - 2048
        r8r <= $signed({1'b0, rsel[8:0], 8'd0});
        hir <= $signed({1'b0, rsel[8:0], 8'd0}) - 18'sd2048;
        st <= S_L1;
      end
      S_L1: begin                                  // lo = hi - W * 256
        lowr <= hir - $signed({1'b0, wsel[8:0], 8'd0});
        st <= S_LV;
      end
      S_LVB: begin                                 // rt's argument: R^2 - alt^2
        sqa <= sqa - a2r; ret <= S_RT; st <= S_SQ0;
      end
      S_RTB: begin                                 // hi's argument: hi^2 - alt^2
        sqa <= sqa - a2r; ret <= S_HI; st <= S_SQ0;
      end
      S_HIB: begin                                 // lo's argument: (lo > 0) ? lo^2 - alt^2 : 0
        sqa <= (lowr > 0) ? sqa - a2r : 40'sd0; ret <= S_LO; st <= S_SQ0;
      end
      S_SQ0: begin                                 // start a root on sqa (zero if it is not positive)
        if (sqa[39] | (sqa == 40'd0)) begin
          sq_out <= 24'd0; st <= ret;
        end else begin
          sq_x <= sqa; sq_rem <= 40'd0; sq_res <= 40'd0; sq_i <= 6'd0; st <= S_SQ;
        end
      end
      S_SQ: begin                                  // one pair of bits
        if (sq_bit) sq_rem <= sq_rem2 - sq_trial; else sq_rem <= sq_rem2;
        sq_res <= sq_res_next;
        sq_x <= {sq_x[37:0], 2'b00};
        sq_i <= sq_i + 6'd1;
        if (sq_i == 6'd19) begin
          sq_out <= sq_res_next[23:0]; st <= ret;
        end
      end
      S_RT: begin
        case (lv)
          2'd0: rt0 <= sq_out; 2'd1: rt1 <= sq_out; default: rt2 <= sq_out;
        endcase
        sqa <= hir * hir; st <= S_RTB;
      end
      S_HI: begin
        hi8v <= sq_out;
        case (lv)
          2'd0: hi0 <= sq_out; 2'd1: hi1 <= sq_out; default: hi2 <= sq_out;
        endcase
        sqa <= (lowr > 0) ? lowr * lowr : 40'sd0; st <= S_HIB;
      end
      S_LO: begin
        case (lv)
          2'd0: lo0 <= (lowr > 0) ? sq_out : 24'sd0;
          2'd1: lo1 <= (lowr > 0) ? sq_out : 24'sd0;
          default: lo2 <= (lowr > 0) ? sq_out : 24'sd0;
        endcase
        if (hi8v > ((lowr > 0) ? $signed(sq_out) : 24'sd0)) begin
          dv_d <= hi8v - ((lowr > 0) ? $signed(sq_out) : 24'sd0); dv_rem <= 25'd0; dv_q <= 25'd0; dv_i <= 5'd0;
          st <= S_DV;
        end else begin
          case (lv)
            2'd0: rw0 <= 25'd0; 2'd1: rw1 <= 25'd0; default: rw2 <= 25'd0;
          endcase
          st <= S_NEXT;
        end
      end
      S_DV: begin
        if (dv_bit) dv_rem <= dv_rem2[24:0] - {1'b0, dv_d}; else dv_rem <= dv_rem2[24:0];
        dv_q <= dv_q_next;
        dv_i <= dv_i + 5'd1;
        if (dv_i == 5'd24) begin
          case (lv)
            2'd0: rw0 <= dv_q_next; 2'd1: rw1 <= dv_q_next; default: rw2 <= dv_q_next;
          endcase
          st <= S_NEXT;
        end
      end
      S_NEXT: begin
        if (lv == 2'd2) begin
          busy <= 1'b0; done <= 1'b1; st <= S_IDLE;
        end else begin
          lv <= lv + 2'd1; st <= S_L0;
        end
      end
      default: st <= S_IDLE;
    endcase

    // ---- the tile query: its centre, its distance, its level against the thresholds ----
    case (qs)
      Q_IDLE: if (qreq && done == 1'b0 && st == S_IDLE) begin
        qmode <= qbig ? 2'd1 : 2'd0; qk <= 4'd0; qall <= 1'b1;
        qbx <= qbig ? (qtx & ~16'sd3) : qtx;
        qbz <= qbig ? (qtz & ~16'sd3) : qtz;
        qs <= Q_CEN;
      end
      Q_CEN: begin                                 // the centre of the tile (or of the large tile's corner qk)
        qx8 <= ({{8{qbx[15]}}, qbx} + $signed({22'd0, qk[1:0]})) * 24'sd4096 + 24'sd2048;
        qz8 <= ({{8{qbz[15]}}, qbz} + $signed({22'd0, qk[3:2]})) * 24'sd4096 + 24'sd2048;
        qs <= Q_DIST;
      end
      Q_DIST: begin                                // the distances, and the larger (the specification's d8)
        qdx = {qx8[23], qx8} - {ux[23], ux};
        qdz = {qz8[23], qz8} - {uz[23], uz};
        if (qdx < 0) qdx = -qdx;
        if (qdz < 0) qdz = -qdz;
        qd <= (qdx > qdz) ? qdx[24:0] : qdz[24:0];
        qs <= Q_LEV;
      end
      Q_LEV: begin                                 // the level: the thresholds in turn, as the loop has them
        if (qd >= {rt0[23], rt0}) qlv <= (qd >= {rt1[23], rt1}) ? ((qd >= {rt2[23], rt2}) ? 2'd3 : 2'd2) : 2'd1;
        else qlv <= 2'd0;
        qs <= Q_NEXT;
      end
      Q_NEXT: begin
        if (qmode == 2'd0) begin
          qlevel <= qlv; qvalid <= 1'b1; qs <= Q_IDLE;
        end else begin
          if (qlv != 2'd3) qall <= 1'b0;
          if (qk == 4'd15) begin
            qfar <= qall & (qlv == 2'd3); qvalid <= 1'b1; qs <= Q_IDLE;
          end else begin
            qk <= qk + 4'd1; qs <= Q_CEN;
          end
        end
      end
      default: qs <= Q_IDLE;
    endcase
  end
endmodule
