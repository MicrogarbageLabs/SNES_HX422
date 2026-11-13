`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_ge2.v -- the second geometry engine (docs/3d-core.md, "Once a
//  frame, not once a band"; emu/r3d_ge2.h has its instruction set, its
//  program and the simulator that is its specification): hx_3d_geo.v's
//  register file, caller and outputs, another instruction set. No
//  accumulator: an instruction reads two RF words and its result is written
//  to the RF, and to one of the raster's fields if asked, when it lands.
//
//  A word waits in D the clocks its wait field says before it goes on (the
//  program's pads, emu/r3d_ge2.h's e_pad_program: its operands landed, the
//  ports free), its RF words read again each clock meanwhile; the stages
//  ahead of it go on.
//
//  The pipeline, an instruction a clock:
//    F   the microcode's word
//    D   the two RF addresses (a word's number + XA, XB or XQ)
//    R   the RF's words
//    E1  ALU: A, A + B, A - B, min, max; a branch's condition; the
//        multiplier's and the reciprocal's operands; OUT2; LDX, SETX, INCQ
//    E2  ALU: the shift and the clamp
//    W   the RF write (and the field)
//  A product: four stages to P (hx_3d_geo.v's multiplier, 40 x 28), an MSU
//  or MAD one more (P -/+ it, 48 bits), then its shift (and half to round),
//  then its constant and clamp, then W. recip30: hx_3d_geo.v's four stages,
//  then W. So a result can be read by an instruction issued 5 later (ALU),
//  9 (MUL), 10 (MSU, MAD), 7 (RCP); a taken branch, a call and a return cost
//  3. The program keeps those distances, lands one result a clock, and
//  doesn't issue a MUL in the clock after an MSU or MAD.
//
//  RAST and DONE hold the front of the pipeline until everything issued has
//  landed (RAST then waits for the raster to take the triangle). The word
//  after a RAST reads no RF word (its operands aren't held).
//
//  The microcode's word, 54 bits:
//    [53:49] op    [48:47] A's mode  [46:40] A's word
//    [39:38] B's mode  [37:31] B's word (a branch's bit number: [33:31])
//    [30] write  [29:28] D's mode  [27:21] D's word
//                (a branch's or call's target: [29:21]; OUT2: [30] a second
//                field, [25:21] it)
//    [20:18] shift (a branch's condition; LDX's and SETX's register)
//    [17] round  [16:15] the product's constant  [14:12] clamp
//    [11] a field  [10:6] which  [5:2] the clocks to wait in D
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_ge2 (
  input             clk,
  input             start,             // run the program from its entry (idle only)
  input       [8:0] entry,             //   (held a clock or more before start)
  output reg        busy = 1'b0,
  input             ext_we,            // the caller's RF writes (idle only)
  input       [8:0] ext_wa,
  input      [47:0] ext_wd,
  output reg        out_we = 1'b0,     // a field of the raster's
  output reg  [4:0] out_f = 5'd0,
  output reg [47:0] out_d = 48'd0,
  output reg        rast_go = 1'b0,    // RAST: the fields are out; draw it
  input             rast_done          //   (a pulse when the raster has taken it)
);
  localparam OP_NOP = 5'd0, OP_LDA = 5'd1, OP_ADD = 5'd2, OP_SUB = 5'd3, OP_MIN = 5'd4, OP_MAX = 5'd5,
             OP_MUL = 5'd6, OP_MSU = 5'd7, OP_MAD = 5'd8, OP_RCP = 5'd9, OP_BR = 5'd10, OP_CALL = 5'd11,
             OP_RET = 5'd12, OP_OUT2 = 5'd13, OP_RAST = 5'd14, OP_DONE = 5'd15, OP_SETX = 5'd16, OP_LDX = 5'd17, OP_INCQ = 5'd19;
  localparam CL_KS = 3'd1, CL_IZ = 3'd2, CL_GE0 = 3'd3, CL_LE239 = 3'd4, CL_LE191 = 3'd5, CL_LE255 = 3'd6, CL_LE48 = 3'd7;

  // ---- the microcode and the register file (two copies: A's and B's) ----
  reg  [53:0] urom [0:511];
  initial $readmemh("hx_3d_ge2_uc.hex", urom);
  reg  [47:0] rfa [0:511];
  reg  [47:0] rfb [0:511];
  initial $readmemh("hx_3d_ge2_rf.hex", rfa);
  initial $readmemh("hx_3d_ge2_rf.hex", rfb);

  wire        freeze;                    // RAST or DONE in E1, not finished: F, D, R and E1 hold
  reg   [3:0] wcnt = 4'd0;                 // the clocks D's word has waited
  wire        d_hold;                    // it waits on: F and D hold, R takes nothing
  reg         redir = 1'b0;              // a branch taken a clock ago: its target fetched now, the three behind it dropped
  reg   [8:0] redir_pc = 9'd0;
  reg   [8:0] pc = 9'd0;
  wire  [8:0] pa = !busy ? entry : redir ? redir_pc : pc;
  reg  [53:0] uw = 54'd0, ur = 54'd0, ue = 54'd0;
  reg   [8:0] pcD = 9'd0, pcR = 9'd0, pcE = 9'd0;
  reg         vD = 1'b0, vR = 1'b0, vE = 1'b0;
  always @(posedge clk) if (!freeze && !d_hold) uw <= urom[pa];
  assign d_hold = busy && vD && !redir && wcnt != uw[5:2];

  // D: the words' addresses
  reg   [8:0] xa = 9'd0, xb = 9'd0, xq = 9'd0;
  function [8:0] idx(input [1:0] m, input [8:0] a, input [8:0] b, input [8:0] q);
    idx = (m == 2'd1) ? a : (m == 2'd2) ? b : (m == 2'd3) ? q : 9'd0;
  endfunction
  wire  [8:0] ra = {2'd0, uw[46:40]} + idx(uw[48:47], xa, xb, xq);
  wire  [8:0] rb = {2'd0, uw[37:31]} + idx(uw[39:38], xa, xb, xq);
  reg  [47:0] qa = 48'd0, qb = 48'd0;
  wire        rf_we;
  wire  [8:0] rf_wa;
  wire [47:0] rf_wd;
  // (read every clock: while a RAST holds E1 the word in R loses its operands to D's. The program's rule:
  // the word after a RAST reads no RF word (a DONE, a branch); the assembler checks it)
  always @(posedge clk) begin
    qa <= rfa[ra];
    if (rf_we) rfa[rf_wa] <= rf_wd;
  end
  always @(posedge clk) begin
    qb <= rfb[rb];
    if (rf_we) rfb[rf_wa] <= rf_wd;
  end

  // R: the result's address (the indexes as they are now)
  wire  [8:0] r_wa = {2'd0, ur[27:21]} + idx(ur[29:28], xa, xb, xq);

  // ---- E1 ----
  reg  signed [47:0] opa = 48'sd0, opb = 48'sd0;
  reg   [8:0] e_wa = 9'd0;
  wire  [4:0] e_op = ue[53:49];
  wire        e_wen = ue[30];
  wire  [2:0] e_sh = ue[20:18];
  wire        e_rnd = ue[17];
  wire  [1:0] e_pa = ue[16:15];
  wire  [2:0] e_cl = ue[14:12];
  wire        e_ofen = ue[11];
  wire  [4:0] e_of = ue[10:6];
  wire        e_alu = e_op == OP_LDA || e_op == OP_ADD || e_op == OP_SUB || e_op == OP_MIN || e_op == OP_MAX;
  wire        e_mul = e_op == OP_MUL || e_op == OP_MSU || e_op == OP_MAD;
  wire        e_hold = vE && !redir && (e_op == OP_RAST || e_op == OP_DONE);
  wire        fire = vE && busy && !redir;          // E1's instruction is the program's
  wire        lt = opa < opb;
  wire        eq = opa == opb;
  wire        bitv = opa[ue[33:31]];
  wire        take =
    (e_sh == 3'd0) ? 1'b1 :
    (e_sh == 3'd1) ? lt :
    (e_sh == 3'd2) ? !lt :
    (e_sh == 3'd3) ? eq :
    (e_sh == 3'd4) ? !eq :
    (e_sh == 3'd5) ? bitv : !bitv;
  wire signed [47:0] alu1 =
    (e_op == OP_ADD) ? opa + opb :
    (e_op == OP_SUB) ? opa - opb :
    (e_op == OP_MIN) ? (lt ? opa : opb) :
    (e_op == OP_MAX) ? (lt ? opb : opa) : opa;

  // ---- E2, W: the ALU's result ----
  reg  signed [47:0] a1 = 48'sd0;
  reg         a_v = 1'b0, a_we = 1'b0, a_ofen = 1'b0;
  reg   [8:0] a_wa = 9'd0;
  reg   [4:0] a_of = 5'd0;
  reg   [2:0] a_sh = 3'd0, a_cl = 3'd0;
  wire signed [47:0] a_shr =
    (a_sh == 3'd1) ? (a1 >>> 4) :
    (a_sh == 3'd2) ? (a1 >>> 6) :
    (a_sh == 3'd3) ? (a1 >>> 8) :
    (a_sh == 3'd4) ? (a1 >>> 14) :
    (a_sh == 3'd5) ? (a1 >>> 16) :
    (a_sh == 3'd6) ? (a1 >>> 30) :
    (a_sh == 3'd7) ? (a1 >>> 24) : a1;
  // (the ALU's clamps: 1..65535, >= 0, <= 239, <= 191, <= 48)
  wire        a_lo = (a_cl == CL_IZ) ? (a_shr < 48'sd1) : (a_cl == CL_GE0) ? a_shr[47] : 1'b0;
  wire signed [47:0] a_hiv = (a_cl == CL_IZ) ? 48'sd65535 : (a_cl == CL_LE239) ? 48'sd239 : (a_cl == CL_LE191) ? 48'sd191 : 48'sd48;
  wire        a_hi = (a_cl == CL_IZ || a_cl == CL_LE239 || a_cl == CL_LE191 || a_cl == CL_LE48) && (a_shr > a_hiv);
  reg  signed [47:0] res_a = 48'sd0;
  reg         wa_v = 1'b0, wa_we = 1'b0, wa_ofen = 1'b0;
  reg   [8:0] wa_wa = 9'd0;
  reg   [4:0] wa_of = 5'd0;

  // ---- the multiplier (hx_3d_geo.v's: six 14-bit pieces, then sums), its operands E1's ----
  wire signed [39:0] mA = opa[39:0];
  wire signed [27:0] mB = opb[27:0];
  wire signed [13:0] ma2 = mA[39:26];
  wire signed [13:0] ma1 = {1'b0, mA[25:13]}, ma0 = {1'b0, mA[12:0]};
  wire signed [13:0] mb1 = mB[27:14];
  wire signed [14:0] mb0 = {1'b0, mB[13:0]};
  reg  signed [28:0] p21 = 29'sd0, p20 = 29'sd0, p11 = 29'sd0, p10 = 29'sd0, p01 = 29'sd0, p00 = 29'sd0;
  reg  signed [43:0] q2 = 44'sd0, q1 = 44'sd0, q0 = 44'sd0, q2r = 44'sd0;
  reg  signed [56:0] s01 = 57'sd0;
  reg  signed [69:0] P = 70'sd0;
  reg  [47:0] praw = 48'd0;
  wire signed [69:0] q2r_s01 = (q2r <<< 26) + s01;
  // a product's tag, a stage behind its numbers: valid, MSU, MAD, write, word, field, shift, round, constant, clamp
  localparam TW = 28;
  reg  [TW-1:0] t1 = {TW{1'b0}}, t2 = {TW{1'b0}}, t3 = {TW{1'b0}}, ts = {TW{1'b0}}, t4 = {TW{1'b0}}, t5 = {TW{1'b0}}, t6 = {TW{1'b0}};
  wire [TW-1:0] t0 = {fire && e_mul, e_op == OP_MSU, e_op == OP_MAD, e_wen, e_wa, e_ofen, e_of, e_sh, e_rnd, e_pa, e_cl};
  `define T_V(t)    t[27]
  `define T_MSU(t)  t[26]
  `define T_MAD(t)  t[25]
  `define T_WE(t)   t[24]
  `define T_WA(t)   t[23:15]
  `define T_OFEN(t) t[14]
  `define T_OF(t)   t[13:9]
  `define T_SH(t)   t[8:6]
  `define T_RND(t)  t[5]
  `define T_PA(t)   t[4:3]
  `define T_CL(t)   t[2:0]
  wire        t3_chain = `T_MSU(t3) | `T_MAD(t3);
  wire [47:0] pacc = `T_MSU(ts) ? P[47:0] - praw : P[47:0] + praw;
  // its shift (and the half to round: the bit under the result's first)
  wire  [2:0] p_sh = `T_SH(t4);
  wire signed [47:0] p_shr =
    (p_sh == 3'd1) ? P[51:4] :
    (p_sh == 3'd2) ? P[53:6] :
    (p_sh == 3'd3) ? P[55:8] :
    (p_sh == 3'd4) ? P[61:14] :
    (p_sh == 3'd5) ? P[63:16] :
    (p_sh == 3'd6) ? {{8{P[69]}}, P[69:30]} :
    (p_sh == 3'd7) ? {{2{P[69]}}, P[69:24]} : P[47:0];
  reg  signed [47:0] sr = 48'sd0;
  // its constant and clamp, side by side: 1920 + p or 1536 - p held to +/-524288 (the bounds moved onto p);
  // <= 255; <= 48
  wire  [1:0] s_pa = `T_PA(t5);
  wire  [2:0] s_cl = `T_CL(t5);
  wire signed [47:0] s_sum = (s_pa == 2'd1) ? 48'sd1920 + sr : (s_pa == 2'd2) ? 48'sd1536 - sr : sr;
  wire        s_ks = s_cl == CL_KS;
  wire        s_neg = s_ks && ((s_pa == 2'd1) ? (sr < -48'sd526208) : (s_pa == 2'd2) ? (sr > 48'sd525824) : (sr < -48'sd524288));
  wire        s_pos = s_ks && ((s_pa == 2'd1) ? (sr > 48'sd522368) : (s_pa == 2'd2) ? (sr < -48'sd522752) : (sr > 48'sd524288));
  wire        s_255 = s_cl == CL_LE255 && sr > 48'sd255;
  wire        s_48 = s_cl == CL_LE48 && sr > 48'sd48;
  reg  signed [47:0] res_m = 48'sd0;

  // ---- recip30 (hx_3d_geo.v's four stages), its operand E1's ----
  reg  [41:0] rz2 = 42'd0;
  reg   [5:0] rl = 6'd0, rl2 = 6'd0, rl3 = 6'd0;
  reg   [8:0] rm = 9'd0;
  reg  [11:0] rt = 12'd0;
  reg  [30:0] rr = 31'd0;
  reg  [11:0] rtab [0:511];
  initial $readmemh("hx_3d_geo_rt.hex", rtab);
  function [5:0] lead(input [41:0] z);
    integer i;
    begin
      lead = 6'd0;
      for (i = 0; i < 42; i = i + 1) if (z[i]) lead = i[5:0];
    end
  endfunction
  wire [41:0] rnorm = rz2 << (6'd41 - rl);
  localparam RW = 17;                      // its tag: valid, write, word, field
  reg  [RW-1:0] c1 = {RW{1'b0}}, c2 = {RW{1'b0}}, c3 = {RW{1'b0}}, c4 = {RW{1'b0}};
  wire [RW-1:0] c0 = {fire && e_op == OP_RCP, e_wen, e_wa, e_ofen, e_of};

  // ---- W: the one write, and the field ----
  wire        m_v = `T_V(t6), r_v = c4[16];
  wire        w_a = wa_v && wa_we, w_m = m_v && `T_WE(t6), w_r = r_v && c4[15];   // (one of them a clock: the program's)
  assign rf_we = w_a || w_m || w_r || (!busy && ext_we);
  assign rf_wa = w_a ? wa_wa : w_m ? `T_WA(t6) : w_r ? c4[14:6] : ext_wa;
  assign rf_wd = w_a ? res_a : w_m ? res_m : w_r ? {17'd0, rr} : ext_wd;
  reg         o2_v = 1'b0;                 // OUT2's second field, a clock on
  reg   [4:0] o2_f = 5'd0;
  reg  [47:0] o2_d = 48'd0;

  // everything issued has landed
  wire        drained = !(a_v | wa_v | `T_V(t1) | `T_V(t2) | `T_V(t3) | `T_V(ts) | `T_V(t4) | `T_V(t5) | `T_V(t6)
                          | c1[16] | c2[16] | c3[16] | c4[16] | o2_v | out_we);
  assign freeze = e_hold && !((e_op == OP_RAST) ? rast_done : drained);
  reg   [8:0] link = 9'd0;

  always @(posedge clk) begin
    // the multiplier
    p21 <= ma2 * mb1; p20 <= ma2 * mb0;
    p11 <= ma1 * mb1; p10 <= ma1 * mb0;
    p01 <= ma0 * mb1; p00 <= ma0 * mb0;
    q2 <= (p21 <<< 14) + p20;
    q1 <= (p11 <<< 14) + p10;
    q0 <= (p01 <<< 14) + p00;
    s01 <= (q1 <<< 13) + q0;
    q2r <= q2;
    t1 <= t0; t2 <= t1; t3 <= t2;
    praw <= q2r_s01[47:0];
    ts <= t3_chain ? t3 : {TW{1'b0}};
    if (`T_V(t3) && !t3_chain) P <= q2r_s01;                // a MUL's
    if (`T_V(ts)) P <= {{22{pacc[47]}}, pacc};              // an MSU's or a MAD's, a stage on
    t4 <= `T_V(ts) ? ts : t3_chain ? {TW{1'b0}} : t3;
    sr <= p_shr + {47'd0, `T_RND(t4) & P[23]};
    t5 <= t4;
    res_m <= s_neg ? -48'sd524288 : s_pos ? 48'sd524288 : s_255 ? 48'sd255 : s_48 ? 48'sd48 : s_sum;
    t6 <= t5;
    // recip30
    rl <= lead(opa[41:0]); rz2 <= opa[41:0];
    rm <= rnorm[40:32]; rl2 <= rl;
    rt <= rtab[rm]; rl3 <= rl2;
    rr <= (rl3 <= 6'd19) ? ({19'd0, rt} << (6'd19 - rl3)) : ({19'd0, rt} >> (rl3 - 6'd19));
    c1 <= c0; c2 <= c1; c3 <= c2; c4 <= c3;
    // the ALU
    a1 <= alu1;
    a_v <= fire && e_alu; a_we <= e_wen; a_wa <= e_wa; a_ofen <= e_ofen; a_of <= e_of; a_sh <= e_sh; a_cl <= e_cl;
    res_a <= a_lo ? ((a_cl == CL_IZ) ? 48'sd1 : 48'sd0) : a_hi ? a_hiv : a_shr;
    wa_v <= a_v; wa_we <= a_we; wa_wa <= a_wa; wa_ofen <= a_ofen; wa_of <= a_of;

    // the field: a result's as it lands, or OUT2's
    out_we <= 1'b0;
    o2_v <= 1'b0;
    if (wa_v && wa_ofen) begin out_we <= 1'b1; out_f <= wa_of; out_d <= res_a; end
    else if (m_v && `T_OFEN(t6)) begin out_we <= 1'b1; out_f <= `T_OF(t6); out_d <= res_m; end
    else if (r_v && c4[5]) begin out_we <= 1'b1; out_f <= c4[4:0]; out_d <= {17'd0, rr}; end
    else if (o2_v) begin out_we <= 1'b1; out_f <= o2_f; out_d <= o2_d; end
    else if (fire && e_op == OP_OUT2) begin
      out_we <= 1'b1; out_f <= e_of; out_d <= opa;
      o2_v <= ue[30]; o2_f <= ue[25:21]; o2_d <= opb;
    end

    if (rast_done) rast_go <= 1'b0;
    if (e_hold && e_op == OP_RAST && drained && !rast_go && !rast_done) rast_go <= 1'b1;

    redir <= 1'b0;
    redir_pc <= (e_op == OP_RET) ? link : ue[29:21];        // (the target, taken or not: only redir waits for the condition)
    if (!busy) begin
      vD <= 1'b0; vR <= 1'b0; vE <= 1'b0; pc <= entry + 9'd1; pcD <= entry; wcnt <= 4'd0;
      if (start) begin busy <= 1'b1; vD <= 1'b1; end
    end else if (!freeze) begin
      if (fire) begin
        case (e_op)
          OP_BR:   if (take) redir <= 1'b1;
          OP_CALL: begin redir <= 1'b1; link <= pcE + 9'd1; end
          OP_RET:  redir <= 1'b1;
          OP_SETX: case (e_sh[1:0])
                     2'd0: xa <= {ue[39:38], ue[37:31]};
                     2'd1: xb <= {ue[39:38], ue[37:31]};
                     default: xq <= {ue[39:38], ue[37:31]};
                   endcase
          OP_LDX:  case (e_sh[1:0])
                     2'd0: xa <= opa[8:0];
                     2'd1: xb <= opa[8:0];
                     default: xq <= opa[8:0];
                   endcase
          OP_INCQ: xq <= xq + 9'd8;
          default: ;
        endcase
      end
      if (fire && e_op == OP_DONE) begin busy <= 1'b0; vD <= 1'b0; vR <= 1'b0; vE <= 1'b0; wcnt <= 4'd0; end
      else begin
        // R -> E1; D -> R and F -> D unless D's word waits (a taken branch's three dropped)
        ue <= ur; pcE <= pcR; vE <= vR && !redir; opa <= qa; opb <= qb; e_wa <= r_wa;
        if (d_hold) begin vR <= 1'b0; wcnt <= wcnt + 4'd1; end
        else begin
          ur <= uw; pcR <= pcD; vR <= vD && !redir;
          pcD <= pa; pc <= pa + 9'd1; vD <= 1'b1; wcnt <= 4'd0;
        end
      end
    end
  end
endmodule
