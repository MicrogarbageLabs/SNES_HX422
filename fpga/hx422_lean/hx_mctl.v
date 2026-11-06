`timescale 1 ns / 1 ns
// ============================================================
//  hx_mctl.v -- the mixer's control engine (rev 0.53, docs/mix-control.md):
//  a small microcoded processor that fills voices from their sound records,
//  steers and stops them, and runs the envelopes after each pass. Its program
//  (mctl.asm, assembled by mcasm.py into hx_mctl_ucode.hex) is what used to
//  be the play machine and the envelope engine. Bit-exact to ref/mix_ref.c
//  through hx_mix.v's bench.
//
//  An instruction is 36 bits: op [35:31], rd [30:26], ra [25:21], rb [20:16],
//  imm [15:0]. A pipeline, one instruction a clock when nothing waits:
//    D  the program ROM's output: it names the two registers to read
//    R  the register file's outputs (two block-RAM copies, one per operand)
//    X  execute, from registered operands; the result is written to the
//       register file on X's last edge
//  A result reaches the instructions behind it by forwarding: from X, and
//  from the clock after (a read on the write's own edge sees the old value).
//  While X waits, R reads its own registers again each clock, so it keeps no
//  copies. A taken branch, JAL or JR costs two clocks; multiplies and shifts
//  hold the pipeline for two more, a voice-word, record or special-register read for one.
//  Shifts are multiplies: x << n is x * 2^n, x >> n the high word of
//  x * 2^(32 - n), on the FPGA's multipliers, which the core has to spare.
//
//  Flags: Z and N from every ALU result, shift and LDS; C (no borrow: a >= b)
//  from ADD, SUB, ADDI, SUBI. Branch conditions (rd): 0 always, 1 Z, 2 NZ,
//  3 C, 4 NC, 5 N, 6 NN, 7 C and NZ (a > b), 8 NC or Z (a <= b).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_mctl #(
  parameter UC_FILE = "hx_mctl_ucode.hex",
  parameter [4:0] SLOW_SA = 5'd7          // the special register read from a block RAM: its LDS takes three clocks (rev 0.57, S_VH)
) (
  input             clk,

  // ---- the voice RAM's port A: the 65816's writes go first ----
  output            va_req,           // this clock: an access at va_addr
  output            va_we,
  output      [8:0] va_addr,
  output     [31:0] va_wd,
  input             va_gnt,           // the access happens this clock
  input      [31:0] va_rd,            // read data, the clock after the grant

  // ---- the sound records (read only; rev 0.59: on the second bus, so an
  //      LDH holds h_rq until h_ok, with the word in h_rd) ----
  output     [10:0] h_addr,
  input      [31:0] h_rd,
  output            h_rq,
  input             h_ok,

  // ---- the 2^(i/256) table, one clock ----
  output      [7:0] x_addr,
  input      [15:0] x_rd,

  // ---- the special registers ----
  output      [4:0] s_addr,           // LDS and STS
  output      [3:0] s_voice,
  output     [31:0] s_wd,
  output            s_we,             // one clock
  input      [31:0] s_rd,             // combinational for s_addr, s_voice
  input             jobs,             // something to do: WAIT ends
  output            idle              // waiting, with nothing to do
);

  localparam O_NOP = 5'd0,  O_ADD = 5'd1,   O_SUB = 5'd2,  O_AND = 5'd3,  O_OR = 5'd4,
             O_XOR = 5'd5,  O_ADDI = 5'd6,  O_SUBI = 5'd7, O_ANDI = 5'd8, O_ORI = 5'd9,
             O_LUI = 5'd10, O_SHLI = 5'd11, O_SHRI = 5'd12, O_SHLV = 5'd13, O_SHRV = 5'd14,
             O_MUL = 5'd15, O_MFHI = 5'd16, O_SEXT8 = 5'd17, O_DSTEP = 5'd18, O_MFQ = 5'd19,
             O_B = 5'd20,   O_LDV = 5'd21,  O_STV = 5'd22, O_LDH = 5'd23, O_LDX = 5'd24,
             O_LDS = 5'd25, O_STS = 5'd26,  O_WAIT = 5'd27, O_JAL = 5'd28, O_JR = 5'd29;

  // does an op write rd?
  function writes(input [4:0] o);
    writes = (o >= O_ADD && o <= O_SEXT8) | (o == O_DSTEP) | (o == O_MFQ) |
             (o == O_LDV) | (o == O_LDH) | (o == O_LDX) | (o == O_LDS) | (o == O_JAL);
  endfunction

  // ---- D: the program ROM, one read ----------------------------------------
  reg [35:0] urom [0:511];
  initial $readmemh(UC_FILE, urom);
  reg [35:0] I = 36'd0;                 // D's instruction (the ROM's output)
  reg        dv = 1'b0;
  reg  [8:0] pc_d = 9'd0;
  reg        boot = 1'b1;               // the first fetch, from 0
  wire [4:0] d_ra = I[25:21], d_rb = I[20:16];

  // ---- R ------------------------------------------------------------------------
  reg [35:0] Ir = 36'd0;
  reg        rv = 1'b0;
  reg  [8:0] pc_r = 9'd0;
  wire [4:0] r_ra = Ir[25:21], r_rb = Ir[20:16];

  // ---- X ---------------------------------------------------------------------------
  reg [35:0] Ix = 36'd0;
  reg        x_slow = 1'b0;             // X holds an LDS of SLOW_SA: decoded in R, off the timing path
  reg        xv = 1'b0;
  reg [31:0] ax = 32'd0, bx = 32'd0;
  wire [4:0] op = Ix[35:31], rd = Ix[30:26];
  wire [15:0] imm = Ix[15:0];
  reg  [1:0] xc = 2'd0;                 // a multi-clock op's clocks so far
  wire       first = xv & (xc == 2'd0);

  // the multiplier: 32 x 32 -> 64, factors and product registered once each
  // (rev 0.58: the product's second register went)
  reg [31:0] ma = 32'd0, mb = 32'd0;
  reg [63:0] mp = 64'd0;
  always @(posedge clk) mp <= ma * mb;
  // the high word is the product's, which holds until the next multiply; the
  // quotient is 16 bits (the program's one divide is 16 steps)
  wire [31:0] hi = mp[63:32];
  reg  [15:0] q = 16'd0;
  reg  [31:0] sq = 32'd0;               // LDS: the special register, latched on its first clock
  reg zf = 1'b0, nf = 1'b0, cf = 1'b0;

  // the ALU
  wire [31:0] simm = {{16{imm[15]}}, imm};
  wire [31:0] zimm = {16'd0, imm};
  wire [31:0] bv   = (op == O_ADDI) ? simm : (op == O_SUBI | op == O_ANDI | op == O_ORI) ? zimm : bx;
  wire        is_sub = (op == O_SUB) | (op == O_SUBI);
  wire [32:0] sum  = is_sub ? ({1'b0, ax} + {1'b0, ~bv} + 33'd1) : ({1'b0, ax} + {1'b0, bv});
  reg  [31:0] alu;
  always @* begin
    case (op)
      O_ADD, O_SUB, O_ADDI, O_SUBI: alu = sum[31:0];
      O_AND, O_ANDI: alu = ax & bv;
      O_OR, O_ORI:   alu = ax | bv;
      O_XOR:         alu = ax ^ bv;
      O_LUI:         alu = {imm, 16'd0};
      O_SEXT8:       alu = {{24{ax[7]}}, ax[7:0]};
      O_MFHI:        alu = hi;
      O_MFQ:         alu = {16'd0, q};
      default:       alu = 32'd0;
    endcase
  end
  wire        alu_op = (op >= O_ADD && op <= O_LUI) | (op == O_SEXT8) | (op == O_MFHI) | (op == O_MFQ);
  wire        sets_c = (op == O_ADD) | (op == O_SUB) | (op == O_ADDI) | (op == O_SUBI);

  // the divide step: t = rd << 1; t >= rb ? (rd = t - rb, Q = Q << 1 | 1) : (rd = t, Q = Q << 1)
  wire [32:0] d_t   = {ax, 1'b0};
  wire [33:0] d_dif = {1'b0, d_t} - {2'b00, bx};
  wire        d_ge  = ~d_dif[33];

  reg cond;
  always @* begin
    case (rd[3:0])
      4'd0: cond = 1'b1;
      4'd1: cond = zf;
      4'd2: cond = ~zf;
      4'd3: cond = cf;
      4'd4: cond = ~cf;
      4'd5: cond = nf;
      4'd6: cond = ~nf;
      4'd7: cond = cf & ~zf;
      4'd8: cond = ~cf | zf;
      default: cond = 1'b0;
    endcase
  end

  // the shifts' second factor: 2^n, or 2^(32 - n) for a right shift, whose
  // result is then the high word (a right shift by 0: 2^0, and the low word)
  wire [4:0]  sn   = (op == O_SHLI || op == O_SHRI) ? imm[4:0] : bx[4:0];
  wire        sright = (op == O_SHRI) | (op == O_SHRV);
  wire [4:0]  sx   = sright ? (5'd0 - sn) : sn;
  wire [31:0] pw2  = 32'd1 << sx;
  wire        is_mul = (op == O_MUL) | (op == O_SHLI) | (op == O_SHRI) | (op == O_SHLV) | (op == O_SHRV);
  wire [31:0] mres = (sright && sn != 5'd0) ? mp[63:32] : mp[31:0];

  // ---- the memories and special registers, straight from X ------------------------
  wire is_va = (op == O_LDV) | (op == O_STV);
  assign va_req  = first & is_va;
  assign va_we   = (op == O_STV);
  assign va_addr = {ax[3:0], imm[4:0]};
  assign va_wd   = bx;
  assign h_addr  = {ax[7:0], imm[2:0]};
  assign h_rq    = xv & (op == O_LDH);
  assign x_addr  = ax[7:0];
  assign s_addr  = imm[4:0];
  assign s_voice = ax[3:0];
  assign s_wd    = bx;
  assign s_we    = first & (op == O_STS);

  // ---- X's completion this clock, and its result ----------------------------------
  reg        x_done;
  reg [31:0] x_res;
  reg        x_br;                      // a redirect, to x_tgt
  reg  [8:0] x_tgt;
  always @* begin
    x_done = 1'b1;
    x_res  = alu;
    x_br   = 1'b0;
    x_tgt  = imm[8:0];
    if (xv) begin
      case (op)
        O_MUL, O_SHLI, O_SHRI, O_SHLV, O_SHRV: begin x_done = (xc == 2'd2); x_res = mres; end
        O_DSTEP: x_res = d_ge ? d_dif[31:0] : d_t[31:0];
        O_B:     x_br = cond;
        O_JAL:   begin x_br = 1'b1; x_res = {23'd0, pc_r}; end   // R holds the next one
        O_JR:    begin x_br = 1'b1; x_tgt = ax[8:0]; end
        O_LDV:   begin x_done = (xc == 2'd1); x_res = va_rd; end
        O_STV:   x_done = va_gnt;
        O_LDH:   begin x_done = h_ok; x_res = h_rd; end   // the second bus (rev 0.59)
        O_LDX:   begin x_done = (xc == 2'd1); x_res = {16'd0, x_rd}; end
        O_LDS:   begin x_done = (xc == (x_slow ? 2'd2 : 2'd1)); x_res = sq; end   // two clocks: the read registered (timing, rev 0.55); SLOW_SA three (rev 0.57)
        O_WAIT:  x_done = jobs;
        default: ;
      endcase
    end
  end
  wire x_we = xv & x_done & writes(op) & (rd != 5'd0);
  wire adv  = ~xv | x_done;             // the pipeline moves this clock
  assign idle = xv & (op == O_WAIT) & ~jobs;

  // ---- the register file: written by X, read for R (or for D, as it moves up) ------
  reg [31:0] rfa [0:31];
  reg [31:0] rfb [0:31];
  integer i;
  initial for (i = 0; i < 32; i = i + 1) begin rfa[i] = 32'd0; rfb[i] = 32'd0; end
  reg        w_we = 1'b0;               // the clock after X: what was written on its edge
  reg  [4:0] w_a = 5'd0;
  reg [31:0] w_v = 32'd0;
  reg [31:0] qa_raw, qb_raw;
  wire [4:0] rd_a = adv ? d_ra : r_ra;
  wire [4:0] rd_b = adv ? d_rb : r_rb;
  always @(posedge clk) begin
    if (x_we) begin rfa[rd] <= x_res; rfb[rd] <= x_res; end
    qa_raw <= rfa[rd_a];
    qb_raw <= rfb[rd_b];
  end
  // R's operands as they'd go to X: X's result, then W's, then the file
  wire [31:0] ra_now = (x_we & (rd == r_ra)) ? x_res : (w_we & (w_a == r_ra)) ? w_v : qa_raw;
  wire [31:0] rb_now = (x_we & (rd == r_rb)) ? x_res : (w_we & (w_a == r_rb)) ? w_v : qb_raw;

  // the ROM's one read (a read in each branch put it in logic, not a block RAM)
  wire [8:0] f_a = x_br ? x_tgt : boot ? 9'd0 : pc_d + 9'd1;
  always @(posedge clk) if (adv) I <= urom[f_a];

  always @(posedge clk) begin
    w_we <= x_we; w_a <= rd; w_v <= x_res;

    if (xv) begin
`ifdef MCTL_TRACE
      if (xc == 2'd0 && op != O_WAIT) $display("mctl %0t pc %0d op %0d rd %0d a=%h b=%h imm %h", $time, pc_r - 9'd1, op, rd, ax, bx, imm);
`endif
      if (first & is_mul) begin ma <= ax; mb <= (op == O_MUL) ? bx : pw2; end
      if (op == O_LDS && (first || x_slow)) sq <= s_rd;   // SLOW_SA: a block RAM's, valid on the second
      if (x_done) xc <= 2'd0;
      else if (!(is_va && !va_gnt)) xc <= xc + 2'd1;   // a voice word waits for its grant
      if (x_done) begin
        if (alu_op) begin zf <= (alu == 32'd0); nf <= alu[31]; if (sets_c) cf <= sum[32]; end
        if (is_mul) begin zf <= (mres == 32'd0); nf <= mres[31]; end
        if (op == O_LDS) begin zf <= (sq == 32'd0); nf <= sq[31]; end
        if (op == O_DSTEP) q <= {q[14:0], d_ge};
      end
    end

    if (adv) begin
      xv <= rv & ~x_br;                 // X takes R
      Ix <= Ir;
      x_slow <= (Ir[35:31] == O_LDS) && (Ir[4:0] == SLOW_SA);
      ax <= ra_now; bx <= rb_now;
      xc <= 2'd0;
      rv <= dv & ~x_br;                 // R takes D
      Ir <= I; pc_r <= pc_d;
      pc_d <= f_a; dv <= 1'b1; boot <= 1'b0;   // D takes the next, or a branch's target
    end
  end

endmodule
