`timescale 1ns / 1ps
// ============================================================
//  hx_ae_sweep.v -- the actor engine's collision: one top-down walk over
//  world rows, every mask byte read once (ref/actor_sweep.c is the same
//  walk in C; ref/actor_ref.c's pairwise collision is the definition).
//
//  Two engines run one row apart, and meet at the end of every row:
//
//    F (fetch) builds row L+1: it merges the previous row's active list
//      (slot order) with the colliders whose box starts on L+1 (they come
//      from the box-top order in slot order, so the merge stays sorted),
//      drops the ones whose box ended, and fetches each survivor's mask row
//      for L+1 from the second bus into the row buffer at its list
//      position. A row with fewer than two actors fetches nothing: the
//      first survivor's fetch waits until a second one turns up.
//    P (pairs) tests row L: every active pair a < b once, one pair per
//      clock through a 6-stage pipeline -- already hit, layer filter, x
//      overlap, align (one shift), AND, leftmost bit. Because the list is
//      in slot order and rows go top-down, hits come out in (cy, a, b)
//      order, so the first 256 are the ones the model lists.
//
//  A hit stops P: the pipeline is dropped, the hit recorded (pair bit,
//  contact, both touched bytes), and the pairs after it are issued again.
//  So no record ever races a read, at about 20 clocks per hit; a pair hits
//  at most once a frame.
//
//  The list RAM has one read port. F (a read every few clocks) wins it;
//  P loses that clock's issue.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_ae_sweep (
  input             clk,
  input             rst,
  input             start,
  input       [7:0] n_c,             // colliders, ranked by box top
  input             coarse,          // 2x2 cells: contacts go out as cell * 2
  output reg        done,            // one clock
  output reg  [8:0] listed,          // contacts written, 0-256
  output reg        overflow,        // more hits than that

  output      [6:0] co_ra,           // box-top order entry
  input      [22:0] co_rd,           // {slot, box y}
  output reg  [6:0] pp_ra,           // pair side, per slot
  input      [33:0] pp_rd,           // {box x, w, layer, mask}
  output      [6:0] pf_ra,           // fetch side, per slot
  input      [53:0] pf_rd,           // {box y, h, mask address, stride, w, box only}

  output reg        res_we,          // this run's results buffer, port A
  output reg [10:0] res_a,
  output reg  [7:0] res_wd,
  input       [7:0] res_rd,

  output            b2_req,
  output     [18:0] b2_addr,
  input             b2_ack,
  input       [7:0] b2_rdata
);

localparam [10:0] R_TOUCHED  = 11'd8;
localparam [10:0] R_CONTACTS = 11'd136;

function [63:0] wmask;                 // pixels 0..w-1 (pixel 0 = bit 63)
  input [6:0] w;
  wmask = ~(64'hFFFF_FFFF_FFFF_FFFF >> w);
endfunction

function [5:0] lead;                   // index of the leftmost set bit from bit 63
  input [63:0] v;
  integer n;
  begin
    lead = 6'd0;
    for (n = 0; n < 64; n = n + 1)
      if (v[n]) lead = 6'd63 - n[5:0];
  end
endfunction

// ---- RAMs -----------------------------------------------------------------------
reg         ls_we;
reg  [7:0]  ls_wa;
reg  [6:0]  ls_wd;
reg  [7:0]  ls_ra;
wire [6:0]  ls_q;
hx_ae_sdp #(.W(7), .AW(8)) u_ls (.clk(clk), .we(ls_we), .wa(ls_wa), .wd(ls_wd), .ra(ls_ra), .rd(ls_q));

reg         rb_we;
reg  [7:0]  rb_wa;
reg  [63:0] rb_wd;
reg  [7:0]  rb_ra;
wire [63:0] rb_q;
hx_ae_sdp #(.W(64), .AW(8)) u_rb (.clk(clk), .we(rb_we), .wa(rb_wa), .wd(rb_wd), .ra(rb_ra), .rd(rb_q));

reg         ht_we;
reg  [9:0]  ht_wa;
reg  [15:0] ht_wd;
reg  [9:0]  ht_ra;
wire [15:0] ht_q;
hx_ae_sdp #(.W(16), .AW(10)) u_ht (.clk(clk), .we(ht_we), .wa(ht_wa), .wd(ht_wd), .ra(ht_ra), .rd(ht_q));

// ---- control ------------------------------------------------------------------------
localparam [2:0] C_IDLE = 3'd0, C_CLR = 3'd1, C_INIT = 3'd2, C_INITW = 3'd3,
                 C_F0 = 3'd4, C_ROW = 3'd5, C_WAIT = 3'd6, C_FIN = 3'd7;
reg  [2:0]  cst;
reg  [9:0]  cc;
reg  signed [16:0] cL, cLn;
reg         cfb, cfin;
reg  [7:0]  cnact;
reg         f_init, f_go, p_go;
reg  signed [16:0] go_L;
reg         go_rb, go_wb;
reg  [7:0]  go_np;

// ---- F --------------------------------------------------------------------------------
localparam [3:0] F_IDLE = 4'd0, F_INIT1 = 4'd1, F_INIT2 = 4'd2, F_HD0 = 4'd3, F_HD1 = 4'd4,
                 F_PICK = 4'd5, F_P1 = 4'd6, F_P2 = 4'd7, F_FA = 4'd8, F_FB = 4'd9,
                 F_FW = 4'd10, F_RF = 4'd11, F_RA1 = 4'd12, F_RA2 = 4'd13, F_P3 = 4'd14;
reg  [3:0]  fst;
reg         f_busy;
reg  signed [16:0] fL;
reg         frb, fwb;
reg  [7:0]  fnp, fo, fpos, f_count, fnext;
reg  [6:0]  adm_slot, old_slot, cand;
reg  [15:0] adm_y;
reg         adm_valid, old_valid, took_old;
// the row being fetched, and the deferred first one
reg  [5:0]  fr, f0r;
reg  [18:0] fbase, f0base;
reg  [3:0]  fsst, f0sst;
reg  [6:0]  fw, f0w;
reg         fbox, f0box, pend0;
reg  [6:0]  tpos;
reg  [18:0] fa;
reg  [2:0]  fk;
reg  [63:0] frow;
wire        f_lreq = (fst == F_HD0);
reg  signed [16:0] f_rq;                 // F_P2 registers the store and the row
reg  [6:0]  pf_hq, pf_wq;
reg  [18:0] pf_baseq;
reg  [3:0]  pf_sstq;
reg         pf_boxq;

wire [15:0] pf_by   = pf_rd[53:38];
wire [6:0]  pf_h    = pf_rd[37:31];
wire [18:0] pf_base = pf_rd[30:12];
wire [3:0]  pf_sst  = pf_rd[11:8];
wire [6:0]  pf_w    = pf_rd[7:1];
wire        pf_box  = pf_rd[0];
wire signed [16:0] f_r = fL - $signed({pf_by[15], pf_by});
wire        have_adm = adm_valid && ($signed({adm_y[15], adm_y}) == fL);
wire [2:0]  f_nb = (fw[6:3] + {3'd0, fw[2:0] != 3'd0}) - 3'd1;   // last byte index

assign co_ra   = (fst == F_INIT1) ? 7'd0 : fnext[6:0];
assign pf_ra   = cand;
assign b2_req  = (fst == F_FB);
assign b2_addr = fa + {16'd0, fk};

// ---- P --------------------------------------------------------------------------------
localparam [3:0] P_IDLE = 4'd0, P_OI0 = 4'd1, P_OI1 = 4'd2, P_OI2 = 4'd3, P_RUN = 4'd4,
                 P_H0 = 4'd5, P_C = 4'd6, P_T1 = 4'd7, P_T2 = 4'd8, P_T3 = 4'd9,
                 P_T4 = 4'd10, P_T5 = 4'd11, P_T6 = 4'd12, P_T7 = 4'd13, P_DONE = 4'd14;
reg  [3:0]  pst;
reg         p_busy;
reg  [15:0] pL;
reg         pb;
reg  [7:0]  pn, qi, qj;
reg  [6:0]  si;
reg  [63:0] row_i;
reg  [15:0] xi;
reg  [6:0]  wi;
reg  [2:0]  li;
reg  [7:0]  ci;
// pipeline
reg         v1, v2, v3, v4, v5;
reg  [7:0]  q1, q2, q3, q4, q5;
reg  [6:0]  j2, j3, j4, j5;
reg  [63:0] rj2, rj3, both4;
reg  signed [16:0] dx3;
reg  [6:0]  wj3;
reg  [2:0]  lj3, lj4, lj5;
reg         ok3, ok4, hit5;
reg  [15:0] w3, w4, w5;
reg  [5:0]  lm5;
reg  [2:0]  pt;
reg  [10:0] cptr;
reg  [15:0] hcx;
reg  [6:0]  hj;                        // the hit being recorded
reg  [2:0]  hlj;
reg  [15:0] hw;

wire        p_issue = (pst == P_RUN) && (qj < pn) && !f_lreq && !(v5 && hit5);
wire [2:0]  pp_lay = pp_rd[10:8];
wire [7:0]  pp_cm  = pp_rd[7:0];
wire [15:0] pp_x   = pp_rd[33:18];
wire [6:0]  pp_w   = pp_rd[17:11];
wire [6:0]  sh_amt = 7'd64 + dx3[6:0];
wire [127:0] sh_full = {rj3, 64'd0} >> sh_amt;
wire        xov = (dx3 < $signed({10'd0, wi})) && (dx3 > -$signed({10'd0, wj3}));

// ---- shared read addresses --------------------------------------------------------------
always @* begin
  if (f_lreq)                                  ls_ra = {frb, fo[6:0]};
  else if (pst == P_OI0)                       ls_ra = {pb, qi[6:0]};
  else                                         ls_ra = {pb, qj[6:0]};
  rb_ra = (pst == P_OI0) ? {pb, qi[6:0]} : {pb, qj[6:0]};
  pp_ra = ls_q;                                // P_OI1: slot i; P_RUN stage 1: slot j
  ht_ra = {si, ls_q[6:4]};
end

always @(posedge clk) begin
  done   <= 1'b0;
  ls_we  <= 1'b0;
  rb_we  <= 1'b0;
  ht_we  <= 1'b0;
  res_we <= 1'b0;
  f_init <= 1'b0;
  f_go   <= 1'b0;
  p_go   <= 1'b0;

  if (rst) begin
    cst <= C_IDLE;
    fst <= F_IDLE;
    pst <= P_IDLE;
    f_busy <= 1'b0;
    p_busy <= 1'b0;
    v1 <= 1'b0; v2 <= 1'b0; v3 <= 1'b0; v4 <= 1'b0; v5 <= 1'b0;
  end else begin
    // ============================================================== control
    case (cst)
      C_IDLE: if (start) begin
        cc <= 10'd0; listed <= 9'd0; overflow <= 1'b0; cptr <= R_CONTACTS;
        cst <= C_CLR;
      end
      C_CLR: begin                     // pair bits, and the touched bytes
        ht_we <= 1'b1; ht_wa <= cc; ht_wd <= 16'd0;
        if (cc < 10'd128) begin res_we <= 1'b1; res_a <= R_TOUCHED + {4'd0, cc[6:0]}; res_wd <= 8'd0; end
        cc <= cc + 10'd1;
        if (cc == 10'd1023) cst <= C_INIT;
      end
      C_INIT: if (n_c == 8'd0) cst <= C_FIN;
              else begin f_init <= 1'b1; cst <= C_INITW; end
      C_INITW: if (!f_init && !f_busy) begin
        cL    <= $signed({adm_y[15], adm_y});
        go_L  <= $signed({adm_y[15], adm_y});
        go_rb <= 1'b1; go_wb <= 1'b0; go_np <= 8'd0;
        f_go  <= 1'b1;
        cfb   <= 1'b0;
        cst   <= C_F0;
      end
      C_F0: if (!f_go && !f_busy) begin cnact <= f_count; cst <= C_ROW; end
      C_ROW: begin
        cfin <= (cnact == 8'd0) && !adm_valid;
        if (cnact >= 8'd2) p_go <= 1'b1;
        cLn <= (cnact == 8'd0) ? $signed({adm_y[15], adm_y}) : cL + 17'sd1;
        if (!((cnact == 8'd0) && !adm_valid)) begin
          go_L  <= (cnact == 8'd0) ? $signed({adm_y[15], adm_y}) : cL + 17'sd1;
          go_rb <= cfb; go_wb <= ~cfb; go_np <= cnact;
          f_go  <= 1'b1;
        end
        cst <= C_WAIT;
      end
      C_WAIT: if (!f_go && !p_go && !f_busy && !p_busy) begin
        if (cfin) cst <= C_FIN;
        else begin
          cL <= cLn; cfb <= ~cfb; cnact <= f_count;
          cst <= C_ROW;
        end
      end
      C_FIN: begin done <= 1'b1; cst <= C_IDLE; end
      default: cst <= C_IDLE;
    endcase

    // ==================================================================== F
    case (fst)
      F_IDLE: if (f_init) begin
        f_busy <= 1'b1; fst <= F_INIT1;
      end else if (f_go) begin
        f_busy <= 1'b1;
        fL <= go_L; frb <= go_rb; fwb <= go_wb; fnp <= go_np;
        fo <= 8'd0; fpos <= 8'd0; pend0 <= 1'b0;
        old_valid <= 1'b0;
        fst <= (go_np != 8'd0) ? F_HD0 : F_PICK;
      end
      F_INIT1: fst <= F_INIT2;                 // box-top entry 0
      F_INIT2: begin
        adm_slot  <= co_rd[22:16];
        adm_y     <= co_rd[15:0];
        adm_valid <= 1'b1;
        fnext     <= 8'd1;
        f_busy    <= 1'b0;
        fst       <= F_IDLE;
      end
      F_HD0: fst <= F_HD1;                     // old list entry fo (this clock wins the port)
      F_HD1: begin old_slot <= ls_q; old_valid <= 1'b1; fst <= F_PICK; end
      F_PICK: begin
        if (old_valid && (!have_adm || old_slot < adm_slot)) begin
          cand <= old_slot; took_old <= 1'b1; fst <= F_P1;
        end else if (have_adm) begin
          cand <= adm_slot; took_old <= 1'b0; fst <= F_P1;
        end else begin
          f_count <= fpos; f_busy <= 1'b0; fst <= F_IDLE;
        end
      end
      F_P1: fst <= F_P2;                       // fetch-side store for cand
      F_P2: begin
        f_rq <= f_r; pf_hq <= pf_h; pf_baseq <= pf_base; pf_sstq <= pf_sst; pf_wq <= pf_w; pf_boxq <= pf_box;
        fst <= F_P3;
      end
      F_P3: begin
        if (f_rq >= $signed({10'd0, pf_hq})) fst <= F_RF;    // its box has ended
        else begin
          ls_we <= 1'b1; ls_wa <= {fwb, fpos[6:0]}; ls_wd <= cand;
          fpos <= fpos + 8'd1;
          if (fpos == 8'd0) begin              // alone so far: fetch it only if a second comes
            f0r <= f_rq[5:0]; f0base <= pf_baseq; f0sst <= pf_sstq; f0w <= pf_wq; f0box <= pf_boxq;
            fst <= F_RF;
          end else begin
            fr <= f_rq[5:0]; fbase <= pf_baseq; fsst <= pf_sstq; fw <= pf_wq; fbox <= pf_boxq;
            tpos <= fpos[6:0];
            pend0 <= (fpos == 8'd1);
            fst <= F_FA;
          end
        end
      end
      F_FA: begin
        fa   <= fbase + {9'd0, {4'd0, fr} * {6'd0, fsst}};
        fk   <= 3'd0;
        frow <= 64'd0;
        fst  <= fbox ? F_FW : F_FB;
        if (fbox) frow <= ~64'd0;
      end
      F_FB: if (b2_ack) begin
        frow[8 * (7 - fk) +: 8] <= b2_rdata;
        fk <= fk + 3'd1;
        if (fk == f_nb) fst <= F_FW;
      end
      F_FW: begin
        rb_we <= 1'b1; rb_wa <= {fwb, tpos}; rb_wd <= frow & wmask(fw);
        if (pend0) begin
          pend0 <= 1'b0;
          fr <= f0r; fbase <= f0base; fsst <= f0sst; fw <= f0w; fbox <= f0box;
          tpos <= 7'd0;
          fst <= F_FA;
        end else fst <= F_RF;
      end
      F_RF: if (took_old) begin
              fo <= fo + 8'd1;
              if (fo + 8'd1 < fnp) fst <= F_HD0;
              else begin old_valid <= 1'b0; fst <= F_PICK; end
            end else fst <= F_RA1;
      F_RA1: fst <= F_RA2;                     // box-top entry fnext
      F_RA2: begin
        if (fnext < n_c) begin
          adm_slot <= co_rd[22:16]; adm_y <= co_rd[15:0]; adm_valid <= 1'b1;
          fnext <= fnext + 8'd1;
        end else adm_valid <= 1'b0;
        fst <= F_PICK;
      end
      default: fst <= F_IDLE;
    endcase

    // ==================================================================== P
    // stage 1: list and row data for the pair issued last clock
    v2 <= v1; q2 <= q1; j2 <= ls_q; rj2 <= rb_q;
    // stage 2: the pair side of j, and the pair word
    v3  <= v2; q3 <= q2; j3 <= j2; rj3 <= rj2;
    dx3 <= $signed({pp_x[15], pp_x}) - $signed({xi[15], xi});
    wj3 <= pp_w; lj3 <= pp_lay; w3 <= ht_q;
    ok3 <= ci[pp_lay] & pp_cm[li] & ~ht_q[j2[3:0]];
    // stage 3: x overlap, align, AND
    v4 <= v3; q4 <= q3; j4 <= j3; lj4 <= lj3; w4 <= w3;
    ok4   <= ok3 & xov;
    both4 <= row_i & sh_full[63:0];
    // stage 4: hit and its leftmost pixel
    v5 <= v4; q5 <= q4; j5 <= j4; lj5 <= lj4; w5 <= w4;
    hit5 <= ok4 & (both4 != 64'd0);
    lm5  <= lead(both4);
    // stage 0: issue
    v1 <= p_issue;
    q1 <= qj;
    if (p_issue) qj <= qj + 8'd1;

    case (pst)
      P_IDLE: if (p_go) begin
        p_busy <= 1'b1;
        pL <= cL[15:0]; pb <= cfb; pn <= cnact; qi <= 8'd0;
        pst <= P_OI0;
      end
      P_OI0: if (qi + 8'd1 >= pn) begin p_busy <= 1'b0; pst <= P_IDLE; end
             else if (!f_lreq) pst <= P_OI1;
      P_OI1: begin si <= ls_q; row_i <= rb_q; pst <= P_OI2; end   // pp_ra = ls_q
      P_OI2: begin
        xi <= pp_x; wi <= pp_w; li <= pp_lay[2:0]; ci <= pp_cm;
        qj <= qi + 8'd1;
        pst <= P_RUN;
      end
      P_RUN: begin
        if (v5 && hit5) begin                  // stop, record, then reissue after it
          v1 <= 1'b0; v2 <= 1'b0; v3 <= 1'b0; v4 <= 1'b0; v5 <= 1'b0;
          qj  <= q5 + 8'd1;
          hcx <= xi + {10'd0, lm5};
          hj  <= j5; hlj <= lj5; hw <= w5;
          pst <= P_H0;
        end else if (qj >= pn && !v1 && !v2 && !v3 && !v4 && !v5) begin
          qi <= qi + 8'd1;
          pst <= P_OI0;
        end
      end
      P_H0: begin
        ht_we <= 1'b1; ht_wa <= {si, hj[6:4]}; ht_wd <= hw | (16'd1 << hj[3:0]);
        pt <= 3'd0;
        if (listed[8]) begin overflow <= 1'b1; pst <= P_T1; end
        else pst <= P_C;
      end
      P_C: begin
        res_we <= 1'b1; res_a <= cptr + {8'd0, pt};
        case (pt)
          3'd0: res_wd <= {1'b0, si};
          3'd1: res_wd <= {1'b0, hj};
          3'd2: res_wd <= coarse ? {hcx[6:0], 1'b0} : hcx[7:0];
          3'd3: res_wd <= coarse ? hcx[14:7] : hcx[15:8];
          3'd4: res_wd <= coarse ? {pL[6:0], 1'b0} : pL[7:0];
          default: res_wd <= coarse ? pL[14:7] : pL[15:8];

        endcase
        pt <= pt + 3'd1;
        if (pt == 3'd5) begin listed <= listed + 9'd1; cptr <= cptr + 11'd6; pst <= P_T1; end
      end
      // touched[a] |= 1 << layer b, touched[b] |= 1 << layer a
      P_T1: begin res_a <= R_TOUCHED + {4'd0, si}; pst <= P_T2; end
      P_T2: pst <= P_T3;
      P_T3: begin res_we <= 1'b1; res_wd <= res_rd | (8'd1 << hlj); pst <= P_T4; end
      P_T4: begin res_a <= R_TOUCHED + {4'd0, hj}; pst <= P_T5; end
      P_T5: pst <= P_T6;
      P_T6: begin res_we <= 1'b1; res_wd <= res_rd | (8'd1 << li); pst <= P_T7; end
      P_T7: pst <= P_RUN;
      default: pst <= P_IDLE;
    endcase
  end
end

endmodule
