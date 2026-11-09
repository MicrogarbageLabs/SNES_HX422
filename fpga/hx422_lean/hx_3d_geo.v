`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_geo.v -- the 3D core's geometry engine (docs/3d-core.md, step 3b):
//  a microcoded accumulator machine that runs the front end (a triangle()
//  call's near-plane clip, projection and setup) for hx_3d_rast.v. The
//  instruction set, the program and a simulator that is the specification
//  are emu/r3d_geo.h; r3d_geocheck -hex writes hx_3d_geo_uc.hex (512 x 36,
//  the microcode) and hx_3d_geo_rf.hex (512 x 48, the register file's
//  constants).
//
//  The pipeline, an instruction a clock: D (the microcode RAM's word; the
//  operand's RF address), R (the RF's word, registered), E (ACC, the RF
//  write, an output, a jump: the two instructions behind a taken one
//  dropped). E waits for a product (five clocks after MUL), for recip30
//  (normalise 4 bits or 1 a clock, divide 2^20 by m 2 bits a clock, shift
//  back) and for the raster (RAST); D and R hold meanwhile. The rules
//  emu/r3d_geo.h's simulator checks are the ones this pipeline needs: no
//  RF word read in the three instructions after its write (it lands a clock
//  after E: 96 MHz), no index used in
//  the two after its SETX (a taken jump clears both), only LD shifts.
//
//  The caller writes the frame's, the band's and the call's values into the
//  RF (ext_*) while the engine is idle, pulses start, serves each RAST
//  (rast_go, then rast_done when the triangle is drawn) and waits for busy
//  to fall (DONE).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_geo (
  input             clk,
  input             start,             // run the program from its entry (idle only)
  output reg        busy = 1'b0,
  input             ext_we,            // the caller's RF writes (idle only)
  input       [8:0] ext_wa,
  input      [47:0] ext_wd,
  output reg        out_we = 1'b0,     // OUT, OUTA: an output field
  output reg  [4:0] out_f = 5'd0,
  output reg [47:0] out_d = 48'd0,
  output reg        rast_go = 1'b0,    // RAST: the triangle's fields are out; draw it
  input             rast_done          //   (a pulse when it's drawn)
);
  localparam OP_NOP = 5'd0, OP_LD = 5'd1, OP_ADD = 5'd2, OP_SUB = 5'd3, OP_RSB = 5'd4, OP_MIN = 5'd5, OP_MAX = 5'd6,
             OP_MUL = 5'd7, OP_RCP = 5'd8, OP_J = 5'd9, OP_CALL = 5'd10, OP_RET = 5'd11, OP_OUT = 5'd12,
             OP_OUTA = 5'd13, OP_RAST = 5'd14, OP_DONE = 5'd15, OP_SETX = 5'd16, OP_INCQ = 5'd17, OP_LDX = 5'd18;
  localparam [8:0] ENTRY = 9'd0;

  // ---- the microcode and the register file ----
  reg  [35:0] urom [0:511];
  initial $readmemh("hx_3d_geo_uc.hex", urom);
  reg  [47:0] rf [0:511];             // 0-127 the program's, 128-511 the cache of projected corners
  initial $readmemh("hx_3d_geo_rf.hex", rf);

  wire  [8:0] pa;                        // the address fetched this clock
  reg   [8:0] pc_d = ENTRY;              // D: uw, the microcode RAM's word
  reg  [35:0] uw = 36'd0;
  always @(posedge clk) uw <= urom[pa];
  reg         vD = 1'b0, vR = 1'b0, vE = 1'b0;
  reg  [35:0] ur = 36'd0, ue = 36'd0;    // R's, E's
  reg   [8:0] pc_r = 9'd0, pc_e = 9'd0;
  reg         rfirst = 1'b0;             // R's first clock: its operand is the RF's output

  // D: the operand's address
  reg   [8:0] xa = 9'd0, xb = 9'd0, xq = 9'd0;
  wire  [1:0] d_sm = uw[30:29];
  wire  [6:0] d_sa = uw[28:22];
  wire  [8:0] ra = {2'd0, d_sa} + (d_sm == 2'd1 ? xa : d_sm == 2'd2 ? xb : 9'd0);
  reg  [47:0] q = 48'd0;
  wire        e_we;                      // E's write, registered (we_r): it lands a clock after E
  wire  [8:0] e_wa;
  wire [47:0] e_wd;
  reg         we_r = 1'b0;
  reg   [8:0] wa_r = 9'd0;
  reg  [47:0] wd_r = 48'd0;
  always @(posedge clk) begin we_r <= e_we; wa_r <= e_wa; wd_r <= e_wd; end
  wire        rf_we = we_r | ext_we;     // (the caller writes only while the engine is idle)
  wire  [8:0] rf_wa = we_r ? wa_r : ext_wa;
  wire [47:0] rf_wd = we_r ? wd_r : ext_wd;
  always @(posedge clk) begin
    q <= rf[ra];
    if (rf_we) rf[rf_wa] <= rf_wd;
  end
  // R: the operand registered (held through a stall)
  reg  [47:0] r_hold = 48'd0, opq = 48'd0;

  // E's fields
  wire  [4:0] e_op = ue[35:31];
  wire  [1:0] e_sm = ue[30:29];
  wire  [6:0] e_sa = ue[28:22];
  wire        e_wen = ue[21];
  wire  [1:0] e_dm = ue[20:19];
  wire  [6:0] e_da = ue[18:12];
  wire [11:0] e_imm = ue[11:0];

  // ---- the multiplier: P = ACC[39:0] x S[27:0], five clocks (six 14-bit pieces, then sums) ----
  reg  signed [39:0] mA = 40'sd0;
  reg  signed [27:0] mB = 28'sd0;
  wire signed [13:0] ma2 = mA[39:26];
  wire signed [13:0] ma1 = {1'b0, mA[25:13]}, ma0 = {1'b0, mA[12:0]};
  wire signed [13:0] mb1 = mB[27:14];
  wire signed [14:0] mb0 = {1'b0, mB[13:0]};
  reg  signed [28:0] p21 = 29'sd0, p20 = 29'sd0, p11 = 29'sd0, p10 = 29'sd0, p01 = 29'sd0, p00 = 29'sd0;
  reg  signed [43:0] q2 = 44'sd0, q1 = 44'sd0, q0 = 44'sd0, q2r = 44'sd0;
  reg  signed [56:0] s01 = 57'sd0;
  reg  signed [69:0] P = 70'sd0;
  reg   [2:0] mc = 3'd0;                 // clocks to the product
  always @(posedge clk) begin
    p21 <= ma2 * mb1; p20 <= ma2 * mb0;
    p11 <= ma1 * mb1; p10 <= ma1 * mb0;
    p01 <= ma0 * mb1; p00 <= ma0 * mb0;
    q2 <= (p21 <<< 14) + p20;
    q1 <= (p11 <<< 14) + p10;
    q0 <= (p01 <<< 14) + p00;
    s01 <= (q1 <<< 13) + q0;
    q2r <= q2;
    P <= (q2r <<< 26) + s01;
  end

  // ---- E ----
  reg  signed [47:0] acc = 48'sd0;
  wire signed [69:0] S = (e_sm == 2'd3) ? P : {{22{opq[47]}}, opq};
  wire signed [47:0] S48 = S[47:0];
  // (the combinational logic as continuous assignments: an always @* doesn't run in simulation until
  // an input changes, and some start and stay at 0)
  wire signed [47:0] alu =               // ADD, SUB, RSB, MIN, MAX (no shift)
    (e_op == OP_ADD) ? acc + S48 :
    (e_op == OP_SUB) ? acc - S48 :
    (e_op == OP_RSB) ? S48 - acc :
    (e_op == OP_MIN) ? ((S48 < acc) ? S48 : acc) :
                       ((S48 > acc) ? S48 : acc);
  wire signed [47:0] shr =               // LD: S shifted
    (e_imm[2:0] == 3'd1) ? S[51:4] :
    (e_imm[2:0] == 3'd2) ? S[53:6] :
    (e_imm[2:0] == 3'd3) ? S[55:8] :
    (e_imm[2:0] == 3'd4) ? S[61:14] :
    (e_imm[2:0] == 3'd5) ? S[63:16] :
    (e_imm[2:0] == 3'd6) ? {{8{S[69]}}, S[69:30]} : S[47:0];

  // recip30(ACC) for RCP: rph 0 normalise, 1 divide, 2 shift back
  reg  [41:0] rz = 42'd0;
  reg signed [7:0] rk = 8'sd0;
  reg   [1:0] rph = 2'd0;
  reg         rbusy = 1'b0, rdone = 1'b0;
  reg  [10:0] rem = 11'd0;
  reg  [21:0] rq = 22'd0;
  reg   [3:0] rn = 4'd0;
  reg  [30:0] rr = 31'd0;
  wire  [9:0] rmm = rz[9:0];
  // two quotient bits a step (rn 0..10): the dividend's bits 21 - 2 rn (never set) and 20 - 2 rn
  // (2^20: set when rn = 0)
  wire [11:0] ra1 = {rem, 1'b0};
  wire        k1  = ra1 >= {2'd0, rmm};
  wire [10:0] rem1 = k1 ? ra1[10:0] - rmm : ra1[10:0];
  wire [11:0] ra2 = {rem1, (rn == 4'd0)};
  wire        k2  = ra2 >= {2'd0, rmm};
  wire [10:0] rem2 = k2 ? ra2[10:0] - rmm : ra2[10:0];

  wire e_mul = vE && e_op == OP_MUL, e_rcp = vE && e_op == OP_RCP, e_rast = vE && e_op == OP_RAST;
  wire stall = vE && ((e_sm == 2'd3 && e_op != OP_J && e_op != OP_CALL && e_op != OP_SETX && mc != 3'd0)
                      || (e_mul && mc != 3'd0)
                      || (e_rcp && !rdone)
                      || (e_rast && !rast_done));
  wire adv = busy && !stall;
  wire commit = vE && adv;

  // jumps
  reg  [8:0] link = 9'd0;
  wire       take =
    (e_imm[11:9] == 3'd0) ? 1'b1 :
    (e_imm[11:9] == 3'd1) ? acc[47] :
    (e_imm[11:9] == 3'd2) ? !acc[47] :
    (e_imm[11:9] == 3'd3) ? acc == 48'sd0 :
    (e_imm[11:9] == 3'd4) ? acc != 48'sd0 :
    (e_imm[11:9] == 3'd5) ? acc[e_sa[5:0]] : !acc[e_sa[5:0]];
  wire redir = commit && ((e_op == OP_J && take) || e_op == OP_CALL || e_op == OP_RET);
  wire [8:0] tgt = (e_op == OP_RET) ? link : e_imm[8:0];
  wire done_now = commit && e_op == OP_DONE;

  // (a continuous assignment: an always @* wouldn't run until an input changed, and busy holds
  // still at 0 until the first start)
  assign pa = (!busy || done_now) ? ENTRY : !adv ? pc_d : redir ? tgt : pc_d + 9'd1;

  // E's result and its RF write
  wire is_alu = e_op == OP_ADD || e_op == OP_SUB || e_op == OP_RSB || e_op == OP_MIN || e_op == OP_MAX;
  assign e_wd = (e_op == OP_LD) ? shr : is_alu ? alu : (e_op == OP_RCP) ? {17'd0, rr} : acc;
  assign e_we = commit && e_wen;
  assign e_wa = {2'd0, e_da} + (e_dm == 2'd1 ? xa : e_dm == 2'd2 ? xb : e_dm == 2'd3 ? xq : 9'd0);

  always @(posedge clk) begin
    out_we <= 1'b0;
    if (mc != 3'd0) mc <= mc - 3'd1;
    if (rast_done) rast_go <= 1'b0;

    // recip30
    if (e_rcp && !rbusy && !rdone && busy) begin rz <= acc[41:0]; rk <= 8'sd0; rph <= 2'd0; rbusy <= 1'b1; end
    if (rbusy) case (rph)
      2'd0:
        if (rz[41:13] != 29'd0)      begin rz <= rz >> 4; rk <= rk + 8'sd4; end
        else if (rz[41:10] != 32'd0) begin rz <= rz >> 1; rk <= rk + 8'sd1; end
        else if (rz[9:5] == 5'd0)    begin rz <= rz << 4; rk <= rk - 8'sd4; end
        else if (!rz[9])             begin rz <= rz << 1; rk <= rk - 8'sd1; end
        else begin rph <= 2'd1; rem <= 11'd0; rq <= 22'd0; rn <= 4'd0; rk <= 8'sd10 - rk; end
      2'd1: begin                                      // 2^20 / m, two bits a clock
        rem <= rem2; rq <= {rq[19:0], k1, k2}; rn <= rn + 4'd1;
        if (rn == 4'd10) begin rph <= 2'd2; rr <= {9'd0, rq[19:0], k1, k2}; end
      end
      default:                                         // shift back by 10 - k
        if (rk >= 8'sd4)       begin rr <= rr << 4; rk <= rk - 8'sd4; end
        else if (rk > 8'sd0)   begin rr <= rr << 1; rk <= rk - 8'sd1; end
        else if (rk <= -8'sd4) begin rr <= rr >> 4; rk <= rk + 8'sd4; end
        else if (rk < 8'sd0)   begin rr <= rr >> 1; rk <= rk + 8'sd1; end
        else begin rbusy <= 1'b0; rdone <= 1'b1; end
    endcase

    if (e_rast && !rast_go && !rast_done && busy) rast_go <= 1'b1;

    if (!busy) begin
      vD <= 1'b0; vR <= 1'b0; vE <= 1'b0; pc_d <= ENTRY; rdone <= 1'b0;
      if (start) begin busy <= 1'b1; vD <= 1'b1; end
    end else begin
      // R stalled: hold its operand
      if (rfirst) r_hold <= q;
      rfirst <= 1'b0;
      if (adv) begin
        if (vE) begin
          case (e_op)
            OP_LD: acc <= shr;
            OP_ADD, OP_SUB, OP_RSB, OP_MIN, OP_MAX: acc <= alu;
            OP_MUL: begin mA <= acc[39:0]; mB <= S[27:0]; mc <= 3'd4; end
            OP_RCP: begin acc <= {17'd0, rr}; rdone <= 1'b0; end
            OP_CALL: link <= pc_e + 9'd1;
            OP_OUT:  begin out_we <= 1'b1; out_f <= e_imm[4:0]; out_d <= S48; end
            OP_OUTA: begin out_we <= 1'b1; out_f <= e_imm[4:0]; out_d <= acc; end
            OP_SETX: case (e_imm[10:9])
                       2'd0: xa <= e_imm[8:0];
                       2'd1: xb <= e_imm[8:0];
                       default: xq <= e_imm[8:0];
                     endcase
            OP_INCQ: xq <= xq + 9'd8;
            OP_LDX: case (e_imm[10:9])
                      2'd0: xa <= acc[8:0];
                      2'd1: xb <= acc[8:0];
                      default: xq <= acc[8:0];
                    endcase
            default: ;
          endcase
        end
        if (done_now) begin busy <= 1'b0; vD <= 1'b0; vR <= 1'b0; vE <= 1'b0; end
        else if (redir) begin vE <= 1'b0; vR <= 1'b0; vD <= 1'b1; pc_d <= tgt; end
        else begin
          ue <= ur; pc_e <= pc_r; vE <= vR; opq <= rfirst ? q : r_hold;
          ur <= uw; pc_r <= pc_d; vR <= vD; rfirst <= 1'b1;
          vD <= 1'b1; pc_d <= pc_d + 9'd1;
        end
      end
    end
  end
endmodule
