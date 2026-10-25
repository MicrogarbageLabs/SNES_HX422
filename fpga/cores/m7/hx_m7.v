`timescale 1ns / 1ps
// ============================================================
//  hx_m7.v -- HX-422 mode 7 math unit (DSP-1 style): the per-line mode 7
//  table for HDMA, POINT_AT, PROJECT, PICK, SINCOS, ATAN2, ROTATE.
//
//  The definition is the C golden model, ref/m7_ref.h: every byte of the
//  table image, every point result and every output register must match
//  it. Design: docs/mode7-unit.md.
//
//  A microcoded engine, small rather than fast: the commands are routines
//  in m7.asm (assembled by m7asm.py into m7_ucode.hex, with the register
//  file's constants in m7_rf.hex). An instruction takes two clocks: A, the
//  ROM word is here and the register file and point RAM are addressed; B,
//  their data is here and the instruction runs. The machine:
//    - ACC, 60 bits, through one adder (LD, ADD, SUB, NEG, ...), the shifts
//      (one bit a clock: SHR 14 takes 14), CLAMP, AND;
//    - N, 46 bits: the numerator, then the quotient of DIVS (a restoring
//      step a clock, through the same adder);
//    - a 32 x 24 multiplier as four DSP partials and a sum, P ready two
//      clocks after the MUL (an instruction reading P one clock too early
//      waits for it);
//    - the register file, 128 x 32 in two M9K copies (two reads a clock):
//      words 0-15 are the SNES's registers, the rest working registers and
//      constants; a result written in B is there for the next A;
//    - IX (an index, a shift count), LC (a loop counter), a two-deep call
//      stack, the table line L and the point PK.
//
//  The SNES's registers (byte index; the interface maps them at $3CC0-$3CDF):
//    0      W  command: bit 0 POINT_AT, 1 TABLE, 2 PROJECT, 3 PICK,
//              4 SINCOS, 5 ATAN2, 6 ROTATE (run in that order), 7 LATCH
//              (the next table image becomes the one read). Ignored while
//              busy, except LATCH.
//           R  status: bit 0 busy, bit 1 a newer table than the one read
//    1      points for PROJECT (0 = 128)
//    2-3 x, 4-5 y, 6-7 z (s12.4); 8-9 yaw, 10-11 pitch; 12-13 focal
//    (1-1023); 14 centre line; 16-17 far
//    18-19 in0, 20-21 in1, 22-23 in2: POINT_AT target x, y, z; SINCOS
//              angle (in0); ATAN2 y, x; ROTATE x, y, angle; PICK sx, sy
//              (10 bits, signed)
//    24-25 out0, 26-27 out1, 30 out flags (PICK: bit 0 floor)
//  POINT_AT writes yaw and pitch. While busy, writes are dropped and reads
//  return nothing useful (the status byte excepted). A read takes a clock.
//  Write a 16-bit register low byte first (a 16-bit store does): a low
//  byte alone clears the high one.
//
//  Point table (2 KB): point k at 16k: x, y, z in (6 bytes), then the
//  result at +8: sx, sy, scale, flags, 0. The SNES writes it while idle.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_m7 #(
  parameter UCODE  = "m7_ucode.hex",
  parameter RFINIT = "m7_rf.hex"
) (
  input             clk,
  input             rst,

  input             reg_we,
  input       [4:0] reg_wa,
  input       [7:0] reg_wd,
  input       [4:0] reg_ra,
  output      [7:0] reg_rd,

  input             tbl_latch,
  input      [10:0] tbl_ra,
  output      [7:0] tbl_rd,

  input             pt_we,           // the SNES, while idle
  input      [10:0] pt_wa,
  input       [7:0] pt_wd,
  input      [10:0] pt_ra,
  output      [7:0] pt_rd,

  output            busy
);

localparam [4:0] O_NOP = 5'd0,  O_LD = 5'd1,   O_ADD = 5'd2,  O_SUB = 5'd3,   O_AND = 5'd4,
                 O_LDI = 5'd5,  O_ADDI = 5'd6, O_SHR = 5'd7,  O_SHL = 5'd8,   O_CLAMP = 5'd9,
                 O_SATU = 5'd10, O_NEG = 5'd11, O_ABSG = 5'd12, O_SGNEG = 5'd13, O_WR = 5'd14,
                 O_MUL = 5'd15, O_DIVS = 5'd16, O_LDN = 5'd17, O_LDQ = 5'd18,  O_BR = 5'd19,
                 O_CALL = 5'd20, O_RET = 5'd21, O_DJNZ = 5'd22, O_SETLC = 5'd23, O_IX = 5'd24,
                 O_TW = 5'd25,  O_TWA = 5'd26, O_LINE = 5'd27, O_PRD = 5'd28,  O_PWR = 5'd29,
                 O_PK = 5'd30,  O_SYS = 5'd31;

// ---- the sequencer's state ------------------------------------------------------
// An instruction takes four clocks: A (the ROM word is here: it is kept,
// and the register file and point RAM are addressed), B0 (the operands are
// here: the adder's second input is chosen and kept), B (it runs: ACC and
// the next PC; B repeats for SHR, SHL, DIVS), C (its result is written to
// the register file; the ROM is read at the next PC).
reg  [8:0]  pc = 9'd0, stk0 = 9'd0, stk1 = 9'd0;
reg  [1:0]  dp = 2'd0;                     // call depth
reg  [1:0]  ph = 2'd0;                     // 0: A, 1: B0, 2: B, 3: C
reg  [6:0]  pend = 7'd0;
reg  [4:0]  ix = 5'd0;
reg  [5:0]  lc = 6'd0, rc = 6'd0;
reg         inrep = 1'b0;
reg  [7:0]  L = 8'd0, pk = 8'd0;
reg         sg = 1'b0;
reg  signed [43:0] acc = 44'sd0;
reg  [43:0] nq = 44'd0;
reg         wpend = 1'b0;                  // C writes ACC to the register file
wire        idle = (pc == 9'd0) && (pend == 7'd0);
assign busy = ~idle;

// ---- the microcode ROM -----------------------------------------------------------
(* ramstyle = "M9K" *) reg [35:0] rom [0:511];
initial $readmemh(UCODE, rom);
reg  [35:0] ir = 36'd0, irr = 36'd0;
always @(posedge clk) ir <= rom[pc];

// A: addresses from the ROM word; B, C: the kept word
wire [6:0]  ra_a = ir[30:24];
wire        ix_a = ir[14] & ((ir[35:31] == O_LD) | (ir[35:31] == O_ADD) | (ir[35:31] == O_SUB) | (ir[35:31] == O_AND));
wire [6:0]  ra_e = ra_a + (ix_a ? {2'd0, ix} : 7'd0);
wire [4:0]  op  = irr[35:31];
wire [6:0]  rb  = irr[23:17];
wire [1:0]  md  = irr[16:15];
wire [14:0] imm = irr[14:0];
wire signed [43:0] imms = {{29{imm[14]}}, imm};

// ---- the multiplier: P = ma * mb, two partials, then their sum ---------------------------
reg  signed [31:0] ma = 32'sd0;
reg  signed [17:0] mb = 18'sd0;
reg  signed [35:0] p_lo = 36'sd0;          // ma[17:0] (unsigned) * mb
reg  signed [31:0] p_hi = 32'sd0;          // ma[31:18] * mb
reg  signed [43:0] mp = 44'sd0;
always @(posedge clk) begin
  p_lo <= $signed({1'b0, ma[17:0]}) * mb;
  p_hi <= $signed(ma[31:18]) * mb;
  mp   <= $signed({{8{p_lo[35]}}, p_lo}) + ($signed({{12{p_hi[31]}}, p_hi}) <<< 18);
end

// ---- the ALU ------------------------------------------------------------------------------------
reg  [31:0] qa, qb;                        // the register file's two reads
reg  [7:0]  pqe = 8'd0, pqo = 8'd0;
reg  signed [43:0] src;
always @* begin
  case (md)
    2'd0: src = {{12{qa[31]}}, qa};
    2'd1: src = {{28{qa[15]}}, qa[15:0]};
    2'd2: src = {{34{qa[9]}}, qa[9:0]};
    default: src = mp;
  endcase
end
wire        fits16 = (acc[43:15] == {29{acc[43]}});
wire        over16 = ~acc[43] & (acc[43:16] != 28'd0);
reg  [43:0] aux;                           // the other values ACC can load
always @* begin
  case (op)
    O_LDQ:   aux = nq;
    O_LINE:  aux = {36'd0, L};
    O_PK:    aux = {36'd0, pk};
    O_PRD:   aux = {{28{pqo[7]}}, pqo, pqe};
    O_CLAMP: aux = acc[43] ? {{29{1'b1}}, 15'd0} : {29'd0, 15'h7FFF};
    default: aux = 44'd65535;              // SATU
  endcase
end
wire [43:0] rs  = {acc[42:0], nq[43]};                   // DIVS: the remainder shifted
// B0 chooses the adder's second input and whether the first is ACC, 0 or
// (DIVS) the shifted remainder; B adds.
reg  [43:0] opb, opb_r = 44'd0;
reg  [1:0]  osel, osel_r = 2'd0;           // 0 ACC, 1 zero, 2 the remainder
reg         cin, cin_r = 1'b0;
always @* begin
  osel = 2'd0; opb = 44'd0; cin = 1'b0;
  case (op)
    O_LD:    begin osel = 2'd1; opb = src; end
    O_ADD:   opb = src;
    O_SUB:   begin opb = ~src; cin = 1'b1; end
    O_AND:   begin osel = 2'd1; opb = acc & src; end
    O_LDI:   begin osel = 2'd1; opb = imms; end
    O_ADDI:  opb = imms;
    O_NEG:   begin osel = 2'd1; opb = ~acc; cin = 1'b1; end
    O_ABSG:  if (acc[43]) begin osel = 2'd1; opb = ~acc; cin = 1'b1; end
    O_SGNEG: if (sg) begin osel = 2'd1; opb = ~acc; cin = 1'b1; end
    O_DIVS:  begin osel = 2'd2; opb = ~{12'd0, qa}; cin = 1'b1; end
    O_LDN:   osel = 2'd1;
    O_LDQ, O_LINE, O_PK, O_PRD: begin osel = 2'd1; opb = aux; end
    O_CLAMP: if (!fits16) begin osel = 2'd1; opb = aux; end
    O_SATU:  if (over16) begin osel = 2'd1; opb = aux; end
    default: ;
  endcase
end
wire [43:0] opa = (osel_r == 2'd1) ? 44'd0 : (osel_r == 2'd2) ? rs : acc;
wire [43:0] sum = opa + opb_r + {43'd0, cin_r};
reg  [43:0] res;
always @* begin
  case (op)
    O_SHR:   res = {acc[43], acc[43:1]};
    O_SHL:   res = {acc[42:0], 1'b0};
    O_DIVS:  res = sum[43] ? rs : sum;
    default: res = sum;
  endcase
end

// ---- control -------------------------------------------------------------------------------
wire        is_rep = (op == O_SHR) | (op == O_SHL) | (op == O_DIVS);
wire [5:0]  rep_n  = (op != O_DIVS && imm[14]) ? {1'b0, ix} : imm[5:0];
wire [5:0]  cnt    = inrep ? rc : rep_n;
wire        inB    = (ph == 2'd2);
wire        disp_wait = (op == O_SYS) & (imm[1:0] == 2'd0) & (pend == 7'd0);
wire        exec = inB & ~disp_wait & ~(is_rep & (cnt == 6'd0));
wire        adv  = inB & ~disp_wait & ~(is_rep & (cnt > 6'd1));
wire        acc_op = (op == O_LD) | (op == O_ADD) | (op == O_SUB) | (op == O_AND) | (op == O_LDI) |
                     (op == O_ADDI) | (op == O_SHR) | (op == O_SHL) | (op == O_CLAMP) | (op == O_SATU) |
                     (op == O_NEG) | (op == O_ABSG) | (op == O_SGNEG) | (op == O_DIVS) | (op == O_LDN) |
                     (op == O_LDQ) | (op == O_PRD) | ((op == O_LINE) & (imm[1:0] == 2'd2)) |
                     ((op == O_PK) & (imm[1:0] == 2'd2));
wire        wb = ((rb != 7'd0) & acc_op & (op != O_LDN)) | (op == O_WR);   // ">R", WR
wire        z  = (acc == 44'sd0), n = acc[43];
reg         cond;
always @* begin
  case (rb[2:0])
    3'd1: cond = z;
    3'd2: cond = ~z;
    3'd3: cond = n;
    3'd4: cond = ~n;
    3'd5: cond = ~n & ~z;
    3'd6: cond = n | z;
    default: cond = 1'b1;
  endcase
end
wire [5:0]  lc_dec = lc - 6'd1;
reg  [8:0]  pc_nx;
always @* begin
  pc_nx = pc + 9'd1;
  case (op)
    O_BR:   if (cond) pc_nx = imm[8:0];
    O_CALL: pc_nx = imm[8:0];
    O_RET:  pc_nx = (dp == 2'd2) ? stk1 : stk0;
    O_DJNZ: if (lc_dec != 6'd0) pc_nx = imm[8:0];
    O_SYS:  if (imm[1:0] == 2'd0)
              pc_nx = pend[0] ? 9'd1 : pend[1] ? 9'd2 : pend[2] ? 9'd3 : pend[3] ? 9'd4 :
                      pend[4] ? 9'd5 : pend[5] ? 9'd6 : 9'd7;
    default: ;
  endcase
end

// ---- the register file: two copies -----------------------------------------------------------
// The SNES writes bytes: a low byte is kept and written with the high byte
// 0, a high byte is written with the low byte kept (a 16-bit store, low byte
// first, lands whole).
reg         rf_we;
reg  [6:0]  rf_wa;
reg  [31:0] rf_wd;
reg  [7:0]  lo_keep = 8'd0;
always @(posedge clk) if (idle & reg_we & ~reg_wa[0]) lo_keep <= reg_wd;
always @* begin
  if (idle) begin                                 // the SNES's bytes
    rf_we = reg_we & (reg_wa != 5'd0);
    rf_wa = {3'd0, reg_wa[4:1]};
    rf_wd = reg_wa[0] ? {16'd0, reg_wd, lo_keep} : {24'd0, reg_wd};
  end else begin                                  // C: the instruction's result
    rf_we = wpend & (ph == 2'd3);
    rf_wa = rb;
    rf_wd = acc[31:0];
  end
end
wire [6:0]  rf_rb = idle ? {3'd0, reg_ra[4:1]} : ir[23:17];
wire [31:0] rf_qa, rf_qb;
hx_m7_rf #(.INIT(RFINIT)) u_rfa (.clk(clk), .we(rf_we), .wa(rf_wa), .wd(rf_wd), .ra(ra_e), .q(rf_qa));
hx_m7_rf #(.INIT(RFINIT)) u_rfb (.clk(clk), .we(rf_we), .wa(rf_wa), .wd(rf_wd), .ra(rf_rb), .q(rf_qb));
always @* begin qa = rf_qa; qb = rf_qb; end

// ---- the table images: even and odd bytes, two 1 KB buffers each -----------------------------
reg         tb_rsel = 1'b0, tb_new = 1'b0, tb_wb = 1'b1;
reg         te_we = 1'b0, to_we = 1'b0;
reg  [9:0]  te_wa = 10'd0, to_wa = 10'd0;
reg  [7:0]  te_wd = 8'd0, to_wd = 8'd0;
(* ramstyle = "M9K" *) reg [7:0] tbe [0:2047];
(* ramstyle = "M9K" *) reg [7:0] tbo [0:2047];
integer k;
initial begin                                   // the HDMA headers, never written again
  for (k = 0; k < 2048; k = k + 1) begin tbe[k] = 8'd0; tbo[k] = 8'd0; end
  for (k = 0; k < 2; k = k + 1) begin
    tbe[1024 * k + 0] = 8'hF0;   tbo[1024 * k + 112] = 8'hF0;
    tbe[1024 * k + 256] = 8'hF0; tbo[1024 * k + 368] = 8'hF0;
    tbe[1024 * k + 512] = 8'hF0; tbo[1024 * k + 624] = 8'hF0;
    tbe[1024 * k + 768] = 8'hF0; tbo[1024 * k + 880] = 8'hF0;
  end
end
reg  [7:0]  tqe = 8'd0, tqo = 8'd0;
reg         trb = 1'b0;
always @(posedge clk) begin
  if (te_we) tbe[{tb_wb, te_wa}] <= te_wd;
  if (to_we) tbo[{tb_wb, to_wa}] <= to_wd;
  tqe <= tbe[{tb_rsel, tbl_ra[10:1]}];
  tqo <= tbo[{tb_rsel, tbl_ra[10:1]}];
  trb <= tbl_ra[0];
end
assign tbl_rd = trb ? tqo : tqe;

// ---- the point table: even and odd bytes ------------------------------------------------------
wire [9:0]  pe_wa = {pk[6:0], (ph == 2'd0) ? ir[3:1] : imm[3:1]};
wire        pe_we = exec & (op == O_PWR);
wire [9:0]  pa_e  = idle ? pt_wa[10:1] : pe_wa;
wire        pwe_e = idle ? (pt_we & ~pt_wa[0]) : pe_we;
wire        pwe_o = idle ? (pt_we & pt_wa[0]) : pe_we;
wire [7:0]  pwd_e = idle ? pt_wd : acc[7:0];
wire [7:0]  pwd_o = idle ? pt_wd : acc[15:8];
(* ramstyle = "M9K" *) reg [7:0] pte [0:1023];
(* ramstyle = "M9K" *) reg [7:0] pto [0:1023];
initial for (k = 0; k < 1024; k = k + 1) begin pte[k] = 8'd0; pto[k] = 8'd0; end
reg  [7:0]  pre = 8'd0, pro = 8'd0;
reg         prb = 1'b0;
always @(posedge clk) begin
  if (pwe_e) pte[pa_e] <= pwd_e;
  if (pwe_o) pto[pa_e] <= pwd_o;
  pqe <= pte[pa_e];
  pqo <= pto[pa_e];
  pre <= pte[pt_ra[10:1]];
  pro <= pto[pt_ra[10:1]];
  prb <= pt_ra[0];
end
assign pt_rd = prb ? pro : pre;

// the table writes: TW k = line L's value, TWA one byte, TWW two at an even address
wire [8:0]  lo9 = (L < 8'd112) ? (9'd1 + {L, 1'b0}) : (9'd226 + {L - 8'd112, 1'b0});
wire [10:0] tw_a = {imm[1:0], lo9};
wire [10:0] tw_b = tw_a + 11'd1;
wire [10:0] twa_a = imm[10:0];

// buffers: a TABLE overwrites ~rsel; if that was the newest, the newest is now rsel
wire tb_start  = exec & (op == O_SYS) & (imm[1:0] == 2'd1);
wire tb_new_nx = (tb_start && tb_new == ~tb_rsel) ? tb_rsel : tb_new;
wire cmd_wr    = reg_we & (reg_wa == 5'd0);

always @(posedge clk) begin
  te_we <= 1'b0;
  to_we <= 1'b0;

  if ((cmd_wr & reg_wd[7]) | tbl_latch) tb_rsel <= tb_new_nx;
  tb_new <= tb_new_nx;
  if (idle & cmd_wr) pend <= reg_wd[6:0];

  if (rst) begin
    pc <= 9'd0; ph <= 2'd0; inrep <= 1'b0; dp <= 2'd0; wpend <= 1'b0;
  end else case (ph)
    2'd0: begin irr <= ir; ph <= 2'd1; end          // A
    2'd1: begin opb_r <= opb; osel_r <= osel; cin_r <= cin; ph <= 2'd2; end   // B0
    2'd3: begin wpend <= 1'b0; ph <= 2'd0; end      // C (the write is rf_we)
    default: begin                                  // B
      if (is_rep && exec) begin
        if (cnt > 6'd1) begin inrep <= 1'b1; rc <= cnt - 6'd1; end
        else inrep <= 1'b0;
      end else if (adv) inrep <= 1'b0;

      if (exec) begin
        if (acc_op) acc <= $signed(res);
        case (op)
          O_LDN:   nq <= acc;
          O_DIVS:  nq <= {nq[42:0], ~sum[43]};
          O_ABSG:  sg <= acc[43];
          O_MUL:   begin ma <= $signed(qa); mb <= $signed(qb[17:0]); end
          O_CALL:  begin if (dp == 2'd0) stk0 <= pc + 9'd1; else stk1 <= pc + 9'd1; dp <= dp + 2'd1; end
          O_RET:   dp <= dp - 2'd1;
          O_DJNZ:  lc <= lc_dec;
          O_SETLC: lc <= imm[5:0];
          O_IX:    case (imm[14:13])
                     2'd0: ix <= imm[4:0];
                     2'd1: ix <= ix + 5'd1;
                     default: ix <= qa[4:0];
                   endcase
          O_LINE:  if (imm[1:0] == 2'd0) L <= 8'd0; else if (imm[1:0] == 2'd1) L <= L + 8'd1;
          O_PK:    if (imm[1:0] == 2'd0) pk <= 8'd0; else if (imm[1:0] == 2'd1) pk <= pk + 8'd1;
          O_TW: begin
            if (!tw_a[0]) begin te_we <= 1'b1; te_wa <= tw_a[10:1]; te_wd <= acc[7:0];
                                to_we <= 1'b1; to_wa <= tw_a[10:1]; to_wd <= acc[15:8]; end
            else begin          to_we <= 1'b1; to_wa <= tw_a[10:1]; to_wd <= acc[7:0];
                                te_we <= 1'b1; te_wa <= tw_b[10:1]; te_wd <= acc[15:8]; end
          end
          O_TWA: begin
            if (imm[11]) begin te_we <= 1'b1; te_wa <= twa_a[10:1]; te_wd <= acc[7:0];
                               to_we <= 1'b1; to_wa <= twa_a[10:1]; to_wd <= acc[15:8]; end
            else if (twa_a[0]) begin to_we <= 1'b1; to_wa <= twa_a[10:1]; to_wd <= acc[7:0]; end
            else begin te_we <= 1'b1; te_wa <= twa_a[10:1]; te_wd <= acc[7:0]; end
          end
          O_SYS:   case (imm[1:0])
                     2'd0: pend <= pend & (pend - 7'd1);       // clear the lowest bit
                     2'd1: tb_wb <= ~tb_rsel;
                     2'd2: tb_new <= tb_wb;
                     default: ;
                   endcase
          default: ;
        endcase
      end
      if (adv) begin pc <= pc_nx; wpend <= wb; ph <= 2'd3; end
    end
  endcase
end

// ---- the SNES's reads: the status, else the register file (idle) --------------------------------------
reg  [4:0]  rd_q = 5'd0;
always @(posedge clk) rd_q <= reg_ra;
assign reg_rd = (reg_ra == 5'd0) ? {6'd0, tb_new != tb_rsel, busy}
              : (rd_q[0] ? qb[15:8] : qb[7:0]);

endmodule

// ---- a register file copy: 128 x 32, read data registered (M9K) ----------------------------
module hx_m7_rf #(
  parameter INIT = "m7_rf.hex"
) (
  input             clk,
  input             we,
  input       [6:0] wa,
  input      [31:0] wd,
  input       [6:0] ra,
  output reg [31:0] q
);
  (* ramstyle = "M9K" *) reg [31:0] m [0:127];
  initial $readmemh(INIT, m);
  always @(posedge clk) begin
    if (we) m[wa] <= wd;
    q <= m[ra];
  end
endmodule
