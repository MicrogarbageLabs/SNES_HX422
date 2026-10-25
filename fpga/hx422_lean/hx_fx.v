`timescale 1 ns / 1 ns
// ============================================================
//  hx_fx.v -- the mixer's effects (rev 0.49): one echo and one reverb for
//  the whole mix, their delay lines in the second bus. Bit-exact to
//  ref/mix_ref.c (EFFECTS), which is the specification.
//
//  A small microcoded engine (fxasm.py assembles its program into
//  hx_fx_ucode.hex), started by the mixer after each pass's voices: one
//  18 x 18 multiply-accumulate a clock, a 256-word data RAM (the echo's
//  history, the comb filters, temporaries), a 16-word coefficient RAM (the
//  parameters, as the 65816 writes them, and constants), and second-bus
//  reads and writes of 16-bit samples through the mixer's port. Every
//  result is sat16(ACC >> 15), or added to the mix unsaturated (ACC >> 15
//  or >> 12). The pipeline: I (the instruction; both RAMs read), 1 (the
//  operands), 2 (the multiply), 3 (the accumulator and every data-RAM
//  write). A bus operation waits in stage I; the stages behind it drain.
//
//  The parameter page, $3CE0-$3CE4 (the mixer decodes it; +5 is its send
//  override): +0 the parameter number, +1..+3 data bytes 0-2, +4 byte 3,
//  which writes the parameter and steps the number. P0-P9 are mix_ref.c's.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_fx #(
  parameter UC_FILE = "hx_fx_ucode.hex"
) (
  input             clk,
  input             pg_we,        // a 65816 write to $3CE0-$3CE4
  input       [2:0] pg_a,
  input       [7:0] din,

  input             start,        // one clock: the pass's voices are done
  output reg        done = 1'b0,  // one clock
  input  signed [23:0] e_l, e_r, e_rv,   // the sends, summed over the voices
  output reg        add_v = 1'b0, // add add_d to the mix's side add_side
  output reg        add_side = 1'b0,
  output reg signed [19:0] add_d = 20'sd0,

  // ---- the second bus, through the mixer's port ----
  output            m_req,
  output     [18:0] m_addr,
  output            m_we,
  output      [7:0] m_wdata,
  input             m_ack,
  input       [7:0] m_rdata
);

  localparam O_NOP = 4'd0, O_MUL = 4'd1, O_MAC = 4'd2, O_RES = 4'd3, O_EXT = 4'd4,
             O_ZERO = 4'd5, O_EMIT = 4'd6, O_SRDE = 4'd7, O_SWRE = 4'd8, O_SRDR = 4'd9,
             O_SWRR = 4'd10, O_BR = 4'd11, O_ESTEP = 4'd12, O_RSTEP = 4'd13, O_DONE = 4'd14;

  // ---- the parameters ---------------------------------------------------------
  reg  [3:0] pn = 4'd0;
  reg  [7:0] l0 = 8'd0, l1 = 8'd0, l2 = 8'd0;
  wire       pw = pg_we & (pg_a == 3'd4);
  wire [31:0] pv = {din, l2, l1, l0};
  reg [16:0] e_base = 17'd0;               // P0[18:2]
  reg [15:0] e_len = 16'd0;                // P1
  reg        e_wen = 1'b0, e_pp = 1'b0, e_known = 1'b0;   // P2[18:16]
  reg  [3:0] r_base = 4'd0;                // P6[18:15]
  reg        r_on = 1'b0, r_known = 1'b0;  // P6[25:24]

  // the coefficient RAM: {hi, lo}, each half 18 bits, signed (P7's damping
  // is 15 bits, unsigned); 10 and 11 hold the constants
  reg [35:0] crf [0:15];
  integer i;
  initial begin
    for (i = 0; i < 16; i = i + 1) crf[i] = 36'd0;
    crf[10] = {18'h04000, 18'h08000};
    crf[11] = {18'h00000, 18'h02000};
  end
  wire [17:0] p_lo = {{2{pv[15]}}, pv[15:0]};
  wire [17:0] p_hi = (pn == 4'd7) ? {3'd0, pv[30:16]} : {{2{pv[31]}}, pv[31:16]};
  reg  [3:0] c_ra;
  reg [35:0] cq;
  always @(posedge clk) begin
    if (pw && pn < 4'd10) crf[pn] <= {p_hi, p_lo};
    cq <= crf[c_ra];
  end

  // ---- the program ----------------------------------------------------------
  reg [35:0] urom [0:255];
  initial $readmemh(UC_FILE, urom);
  reg [35:0] I = 36'd0;
  reg  [8:0] pc = 9'd0;
  reg        run = 1'b0;
  wire [3:0] op   = run ? I[35:32] : O_NOP;
  wire [7:0] fa   = I[31:24];
  wire       mH = I[14], mT = I[13], mP = I[12];
  wire [5:0] fa6  = I[31:26];
  wire [12:0] off1 = I[25:13], off0 = I[12:0];

  // ---- the engine's state ---------------------------------------------------
  reg [15:0] epos = 16'd0;
  reg        efull = 1'b0, erst = 1'b0;
  reg  [2:0] hp = 3'd0;
  reg [12:0] rp0 = 13'd0, rp1 = 13'd0;
  reg        tk = 1'b0, rfull = 1'b0, rrst = 1'b0;

  wire       is_rv = (op == O_SRDR) | (op == O_SWRR);
  wire [2:0] lo3 = (mH ? fa[2:0] + hp : fa[2:0]) ^ {2'd0, mP & e_pp};
  wire [7:0] am  = is_rv ? {2'd0, fa6} : {fa[7:4], fa[3] | (mT & tk), lo3};

  // branches
  reg        cond;
  always @* begin
    case (I[31:29])
      3'd0: cond = 1'b1;
      3'd1: cond = (e_len == 16'd0);
      3'd2: cond = ~r_on;
      3'd3: cond = erst;
      3'd4: cond = rrst;
      default: cond = 1'b0;
    endcase
  end
  wire       taken = (op == O_BR) & cond;

  // the second bus: two bytes, low first. The request, address and data go
  // out from registers (the ROM -> decode -> address adder -> arbiter path
  // missed 96 MHz by 0.6 ns), so each reflects the clock before: a read
  // asks from the instruction's second clock, a write from its third (the
  // data RAM's output is the instruction's from its second)
  wire       elive = e_known | efull, rlive = r_known | rfull;
  wire       is_w  = (op == O_SWRE) | (op == O_SWRR);
  wire       need  = ((op == O_SRDE) & elive) | ((op == O_SWRE) & e_wen)
                   | ((op == O_SRDR) & rlive) | (op == O_SWRR);
  reg        mb = 1'b0, first = 1'b0;
  reg [15:0] S = 16'd0;
  wire       adv = ~need | (m_ack & mb);
  wire       mbn = mb ^ (need & m_ack);          // the byte after this clock
  wire [16:0] e_slot = e_base + {1'b0, epos};
  wire [12:0] ridx = (tk ? rp1 : rp0) + (tk ? off1 : off0);
  reg  [17:0] dq;
  reg         q_req = 1'b0, q_we = 1'b0;
  reg  [18:0] q_addr = 19'd0;
  reg   [7:0] q_wd = 8'd0;
  always @(posedge clk) begin
    q_req  <= need & ~adv & ~(is_w & first);
    q_addr <= is_rv ? {r_base, tk, ridx, mbn} : {e_slot, I[0], mbn};
    q_we   <= is_w;
    q_wd   <= mbn ? dq[15:8] : dq[7:0];
  end
  assign m_req   = q_req;
  assign m_addr  = q_addr;
  assign m_we    = q_we;
  assign m_wdata = q_wd;

  wire       fetch = start | (run & adv & (op != O_DONE));
  wire [8:0] npc = start ? 9'd0 : taken ? I[8:0] : pc + 9'd1;
  always @(posedge clk) if (fetch) I <= urom[npc[7:0]];

  // ---- the data RAM -------------------------------------------------------------
  reg [17:0] drf [0:255];
  initial for (i = 0; i < 256; i = i + 1) drf[i] = 18'd0;
  reg        d_we;
  reg  [7:0] d_wa;
  reg [17:0] d_wd;
  always @(posedge clk) begin
    if (d_we) drf[d_wa] <= d_wd;
    dq <= drf[am];
  end
  always @* c_ra = I[23:20];

  // ---- the pipeline ---------------------------------------------------------------
  reg  [3:0] p1_op = O_NOP, p2_op = O_NOP, p3_op = O_NOP;
  reg  [7:0] p1_a, p2_a, p3_a;
  reg  [1:0] p1_x, p2_x, p3_x;
  reg        p1_z, p2_z, p3_z;
  reg  [1:0] p1_bs;
  reg  [1:0] p1_bk;
  reg        p1_ng;
  reg signed [17:0] ma, mbv;
  reg signed [35:0] mp, acc = 36'sd0;

  wire [17:0] c_lo = cq[17:0], c_hi = cq[35:18];
  reg  [7:0] c_by;
  always @* begin
    case (p1_bk)
      2'd0: c_by = c_lo[7:0];
      2'd1: c_by = c_lo[15:8];
      2'd2: c_by = c_hi[7:0];
      default: c_by = c_hi[15:8];
    endcase
  end
  wire [17:0] ob = (p1_bs == 2'd0) ? c_lo : (p1_bs == 2'd1) ? c_hi : {{2{c_by[7]}}, c_by, 8'd0};

  wire signed [20:0] r21 = acc[35:15];
  wire signed [15:0] res = (r21 > 21'sd32767) ? 16'sh7FFF : (r21 < -21'sd32768) ? 16'sh8000 : r21[15:0];
  reg  signed [23:0] xin;
  always @* xin = (p3_x == 2'd0) ? e_l : (p3_x == 2'd1) ? e_r : e_rv;
  wire signed [15:0] xsat = (xin > 24'sd32767) ? 16'sh7FFF : (xin < -24'sd32768) ? 16'sh8000 : xin[15:0];

  always @* begin
    d_we = 1'b0;
    d_wa = p3_a;
    d_wd = 18'd0;
    case (p3_op)
      O_RES:  begin d_we = 1'b1; d_wd = {{2{res[15]}}, res}; end
      O_EXT:  begin d_we = 1'b1; d_wd = {{2{xsat[15]}}, xsat}; end
      O_ZERO: d_we = 1'b1;
      O_SRDE, O_SRDR: begin d_we = 1'b1; d_wd = p3_z ? 18'd0 : {{2{S[15]}}, S}; end
      default: ;
    endcase
  end

  always @(posedge clk) begin
    done  <= 1'b0;
    add_v <= 1'b0;

    // the parameter page
    if (pg_we) begin
      case (pg_a)
        3'd0: pn <= din[3:0];
        3'd1: l0 <= din;
        3'd2: l1 <= din;
        3'd3: l2 <= din;
        default: ;
      endcase
    end
    if (pw) pn <= pn + 4'd1;

    // the front: fetch, branches, the bus, the steps
    if (start) begin run <= 1'b1; pc <= 9'd0; end
    else if (fetch) pc <= npc;
    if (run & (op == O_DONE)) run <= 1'b0;
    first <= fetch;
    if (need & m_ack) begin
      mb <= ~mb;
      if (mb) S[15:8] <= m_rdata; else S[7:0] <= m_rdata;
    end
    if (taken & (I[31:29] == 3'd3)) erst <= 1'b0;
    if (taken & (I[31:29] == 3'd4)) rrst <= 1'b0;
    if (op == O_ESTEP) begin
      hp <= hp - 3'd1;
      if (epos + 16'd1 == e_len) begin epos <= 16'd0; efull <= 1'b1; end
      else epos <= epos + 16'd1;
    end
    if (op == O_RSTEP) begin
      if (tk) rp1 <= rp1 - 13'd1; else rp0 <= rp0 - 13'd1;
      if (tk & (rp1 == 13'd1)) rfull <= 1'b1;
      tk <= ~tk;
    end
    // a parameter write: its restart wins over a step in the same clock
    if (pw) begin
      case (pn)
        4'd0: e_base <= pv[18:2];
        4'd1: begin e_len <= pv[15:0]; epos <= 16'd0; efull <= 1'b0; erst <= 1'b1; end
        4'd2: {e_known, e_pp, e_wen} <= pv[18:16];
        4'd6: begin
          r_base <= pv[18:15]; {r_known, r_on} <= pv[25:24];
          rp0 <= 13'd0; rp1 <= 13'd0; tk <= 1'b0; rfull <= 1'b0; rrst <= 1'b1;
        end
        default: ;
      endcase
    end

    // stage 1
    p1_op <= adv ? op : O_NOP;
    p1_a  <= am;
    p1_x  <= I[1:0];
    p1_z  <= ((op == O_SRDE) & ~elive) | ((op == O_SRDR) & ~rlive);
    p1_bs <= I[19:18];
    p1_bk <= I[17:16];
    p1_ng <= I[15];
    // stage 2
    p2_op <= p1_op; p2_a <= p1_a; p2_x <= p1_x; p2_z <= p1_z;
    ma  <= dq;
    mbv <= p1_ng ? -$signed(ob) : $signed(ob);
    // stage 3
    p3_op <= p2_op; p3_a <= p2_a; p3_x <= p2_x; p3_z <= p2_z;
    mp <= ma * mbv;
    // stage 4: the accumulator, the mix, the end
    if (p3_op == O_MUL) acc <= mp;
    if (p3_op == O_MAC) acc <= acc + mp;
    if (p3_op == O_EMIT) begin
      add_v    <= 1'b1;
      add_side <= p3_x[0];
      add_d    <= p3_x[1] ? acc[31:12] : acc[34:15];
    end
    if (p3_op == O_DONE) done <= 1'b1;
  end

endmodule
