`timescale 1ns / 1ps
// ============================================================
//  hx_collider.v -- HX-422 actor collider (release-phase engine)
//
//  Hardware form of HX-421's hx421_mask_overlap (runtime/hx421_mask.c),
//  driven by a table the 65816 owns. No state survives between runs: each
//  `start` walks the table fresh. Formats are in ref/collide_ref.h.
//
//    1. Load: read each entry (and, if active, its frame descriptor header)
//       into a 64-entry actor store in block RAM.
//    2. Broad: every pair i < j, both active, each one's mask accepting the
//       other's layer, boxes overlapping (exclusive edges). The test is split
//       over two cycles (dx/dy registered, then compared).
//    3. Narrow: walk the overlap band top-down. Load both rows (MSB-first,
//       bits past w cleared; box-only frames synthesise all-ones rows),
//       shift the row of the actor further RIGHT right by |dx|, AND. The
//       first non-zero row's leftmost bit is the contact. (Shifting the
//       right-hand row keeps one shifter direction: hx421_mask.c shifts B
//       left when dx < 0, which gives the same bits and the same contact.)
//    4. Record {i, j, cx, cy}; the 65th hit sets overflow and stops.
//
//  Timing: the actor store's read data is registered (the register packs
//  into the M9K, no LEs), so block-RAM output never reaches arithmetic or
//  next-state logic in the same cycle. Reads take two cycles (S_PI -> S_PIX
//  -> S_PIW, S_PJ -> S_PJX -> S_PJW).
//
//  Size over speed: every byte fetch walks one incrementing pointer; the
//  row-offset multiply accumulates straight into the row pointers; the
//  alignment shift runs 8 bits then 1 bit per cycle; the leading-one search
//  reuses that right shift (shift until zero, count). No multipliers.
//
//  PSRAM read port: hold rd_req and rd_addr until rd_ack (HX-421 lesson:
//  never a one-cycle request). rd_addr is a byte address, always even;
//  rd_data = {byte[addr], byte[addr+1]}, the FXPak ROM_DATA order.
//
//  Result port writes bytes: [0] count, [1] overflow, [2+6k..] a, b, cx lo,
//  cx hi, cy lo, cy hi. Descriptors must have 1 <= w,h <= 64 and stride 0
//  or (w+7)/8 (the low 4 bits of stride are stored).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_collider (
  input             clk,
  input             rst,

  input             start,
  input      [23:0] table_base,
  input      [6:0]  n_actors,        // clamped to 64
  output reg        busy,
  output reg        done,            // one-cycle pulse

  output            rd_req,
  output     [23:0] rd_addr,
  input             rd_ack,
  input      [15:0] rd_data,

  output reg        res_we,
  output reg [8:0]  res_addr,
  output reg [7:0]  res_data
);

localparam [4:0]
  S_IDLE   = 5'd0,  S_FB     = 5'd1,  S_RD     = 5'd2,  S_LOOP   = 5'd3,
  S_LENT_B = 5'd4,  S_LDSC_B = 5'd5,  S_LWR    = 5'd6,  S_PI     = 5'd7,
  S_PIW    = 5'd8,  S_PJ     = 5'd9,  S_PJW    = 5'd10, S_PJD    = 5'd11,
  S_NSET   = 5'd12, S_MULA   = 5'd13, S_MULB   = 5'd14, S_ROW    = 5'd15,
  S_LA     = 5'd16, S_LA_B   = 5'd17, S_LB     = 5'd18, S_LB_B   = 5'd19,
  S_SH     = 5'd20, S_AND    = 5'd21, S_TEST   = 5'd22, S_CLZ    = 5'd23,
  S_REC    = 5'd24, S_WR     = 5'd25, S_ADV    = 5'd26, S_FIN    = 5'd27,
  S_FIN2   = 5'd28, S_PIX    = 5'd29, S_PJX    = 5'd30;

reg [4:0] state, ret;

// ---- byte fetch: one pointer, through a one-word cache ----------------------
reg [23:0] fp;                 // stable for the whole of S_FB/S_RD
reg [22:0] cw_addr;
reg [15:0] cw_data;
reg        cw_valid;
wire       fb_hit  = cw_valid && (cw_addr == fp[23:1]);
wire [7:0] fb_byte = fp[0] ? cw_data[7:0] : cw_data[15:8];

assign rd_req  = (state == S_RD);
assign rd_addr = {fp[23:1], 1'b0};

// ---- loader scratch ----------------------------------------------------------
reg  [23:0] ent;
reg  [15:0] lx, ly;
reg  [23:0] lfp;
reg         lact;
reg  [2:0]  llay;
reg  [7:0]  lcm, lox, loy;
reg  [6:0]  lw, lh;
reg  [3:0]  lst;

// ---- actor store: {act, layer[2:0], cmask, w[6:0], h[6:0], stride[3:0],
//                    bx[15:0], by[15:0], mptr[23:0]} = 86 bits ---------------
reg  [85:0] astore [0:63];
reg  [6:0]  i, j, n;
wire [5:0]  as_raddr = (state == S_PI) ? i[5:0] : j[5:0];
// written in S_LWR, when fp has just stepped past the descriptor header
wire [85:0] as_wdata = {lact, llay, lcm, lw, lh, lst,
                        lx + {{8{lox[7]}}, lox}, ly + {{8{loy[7]}}, loy}, fp};
reg  [85:0] as_q0, as_q;       // as_q0 = RAM data, as_q = its output register
always @(posedge clk) begin
  if (state == S_LWR) astore[i[5:0]] <= as_wdata;
  as_q0 <= astore[as_raddr];
  as_q  <= as_q0;
end

// B = the entry being read (j); it stays on as_q for the whole narrow phase
wire        Bact = as_q[85];
wire [2:0]  Blay = as_q[84:82];
wire [7:0]  Bcm  = as_q[81:74];
wire [6:0]  Bw   = as_q[73:67];
wire [6:0]  Bh   = as_q[66:60];
wire [3:0]  Bst  = as_q[59:56];
wire [15:0] Bx   = as_q[55:40];
wire [15:0] By   = as_q[39:24];
wire [23:0] Bmp  = as_q[23:0];

// A = entry i, latched once per outer loop
reg         Aact;
reg  [2:0]  Alay;
reg  [7:0]  Acm;
reg  [6:0]  Aw, Ah;
reg  [3:0]  Ast;
reg  [15:0] Ax, Ay;
reg  [23:0] Amp;

// ---- broad phase: register dx/dy (cycle 1), compare (cycle 2) --------------------
reg               ok_q;
reg  signed [16:0] dx_q, dy_q;
wire signed [16:0] sAw  = {10'd0, Aw};
wire signed [16:0] sAh  = {10'd0, Ah};
wire signed [16:0] dxBw = dx_q + $signed({10'd0, Bw});
wire signed [16:0] dyBh = dy_q + $signed({10'd0, Bh});
wire xa_ok = (dx_q < sAw);           // B starts left of A's right edge
wire xb_ok = (dxBw > 0);             // B ends right of A's left edge
wire ya_ok = (dy_q < sAh);
wire yb_ok = (dyBh > 0);
wire boxes_d = xa_ok && xb_ok && ya_ok && yb_ok;
wire pair_ok = Bact & Acm[Blay] & Bcm[Alay];

// ---- narrow phase ----------------------------------------------------------------
reg         rightB;           // B is the right-hand actor (dx >= 0)
reg  [5:0]  sh, shc;          // |dx| and its per-row countdown
reg  [6:0]  yA, yEnd, rB0;    // band rows in A's space; B's first row
reg  [23:0] rbA, rbB;         // current row addresses
reg  [3:0]  mcnt;
reg  [3:0]  nbA_q, nbB_q;     // bytes per row actually used
reg  [7:0]  lmA_q, lmB_q;     // last-byte masks (keep pixels < w)
reg         boxA_q, boxB_q;   // box-only frames: synthesise all-ones rows
reg  [3:0]  stB_q;
reg  [63:0] rA, rB;
reg  [3:0]  k;
reg  [6:0]  s;                // right shifts until the AND result is zero
reg  [2:0]  t;
reg  [6:0]  count;
reg         ovf;
reg  [8:0]  resptr;

function [7:0] lastmask;
  input [6:0] w;
  lastmask = (w[2:0] == 3'd0) ? 8'hFF : (8'hFF << (4'd8 - {1'b0, w[2:0]}));
endfunction

wire [7:0] mA = (k == nbA_q - 4'd1) ? lmA_q : 8'hFF;
wire [7:0] mB = (k == nbB_q - 4'd1) ? lmB_q : 8'hFF;

// leftmost set bit of the AND = 64 - (shifts until zero)
wire [15:0] cx = (rightB ? Ax : Bx) + {9'd0, (7'd64 - s)};
wire [15:0] cy = Ay + {9'd0, yA};

always @(posedge clk) begin
  res_we <= 1'b0;
  done   <= 1'b0;
  if (rst) begin
    state    <= S_IDLE;
    busy     <= 1'b0;
    cw_valid <= 1'b0;
  end else
  case (state)
    // ---------------------------------------------------------------- control
    S_IDLE: if (start) begin
      busy     <= 1'b1;
      n        <= (n_actors > 7'd64) ? 7'd64 : n_actors;
      i        <= 7'd0;
      ent      <= table_base;
      cw_valid <= 1'b0;            // PSRAM may have changed since last run
      count    <= 7'd0;
      ovf      <= 1'b0;
      resptr   <= 9'd2;
      state    <= S_LOOP;
    end

    // ------------------------------------------------------------ byte fetch
    S_FB: state <= fb_hit ? ret : S_RD;
    S_RD: if (rd_ack) begin
      cw_data  <= rd_data;
      cw_addr  <= fp[23:1];
      cw_valid <= 1'b1;
      state    <= S_FB;
    end

    // ------------------------------------------------------------------ load
    S_LOOP: if (i == n) begin i <= 7'd0; state <= S_PI; end
            else begin k <= 4'd0; fp <= ent; ret <= S_LENT_B; state <= S_FB; end
    S_LENT_B: begin
      case (k)
        4'd0: lx[7:0]    <= fb_byte;
        4'd1: lx[15:8]   <= fb_byte;
        4'd2: ly[7:0]    <= fb_byte;
        4'd3: ly[15:8]   <= fb_byte;
        4'd4: lfp[7:0]   <= fb_byte;
        4'd5: lfp[15:8]  <= fb_byte;
        4'd6: lfp[23:16] <= fb_byte;
        4'd7: lact       <= fb_byte[7];
        4'd8: llay       <= fb_byte[2:0];
        default: lcm     <= fb_byte;
      endcase
      if (k == 4'd9) begin
        k <= 4'd0;
        if (lact) begin fp <= lfp; ret <= S_LDSC_B; state <= S_FB; end
        else state <= S_LWR;
      end else begin k <= k + 4'd1; fp <= fp + 24'd1; state <= S_FB; end
    end
    S_LDSC_B: begin
      case (k)
        4'd0: lw  <= fb_byte[6:0];
        4'd1: lh  <= fb_byte[6:0];
        4'd2: lst <= fb_byte[3:0];
        4'd3: lox <= fb_byte;
        default: loy <= fb_byte;
      endcase
      fp <= fp + 24'd1;            // after byte 4 this is the mask pointer
      if (k == 4'd4) state <= S_LWR;
      else begin k <= k + 4'd1; state <= S_FB; end
    end
    S_LWR: begin                   // as_wdata goes into astore[i] this edge
      i     <= i + 7'd1;
      ent   <= ent + 24'd16;
      state <= S_LOOP;
    end

    // ------------------------------------------------------------ pair walk
    S_PI:  state <= (i + 7'd1 >= n) ? S_FIN : S_PIX;
    S_PIX: state <= S_PIW;         // RAM output register
    S_PIW: begin
      {Aact, Alay, Acm, Aw, Ah, Ast, Ax, Ay, Amp} <= as_q;
      j     <= i + 7'd1;
      state <= S_PJ;
    end
    S_PJ:  if (!Aact) begin i <= i + 7'd1; state <= S_PI; end   // inactive A: next i
           else state <= S_PJX;
    S_PJX: state <= S_PJW;         // RAM output register
    S_PJW: begin
      dx_q  <= $signed({Bx[15], Bx}) - $signed({Ax[15], Ax});
      dy_q  <= $signed({By[15], By}) - $signed({Ay[15], Ay});
      ok_q  <= pair_ok;
      state <= S_PJD;
    end
    S_PJD: if (ok_q && boxes_d) state <= S_NSET;
           else if (j + 7'd1 == n) begin i <= i + 7'd1; state <= S_PI; end
           else begin j <= j + 7'd1; state <= S_PJ; end

    // --------------------------------------------------------------- narrow
    S_NSET: begin
      rightB <= ~dx_q[16];
      sh     <= dx_q[16] ? (6'd0 - dx_q[5:0]) : dx_q[5:0];
      yA     <= dy_q[16] ? 7'd0 : dy_q[6:0];
      yEnd   <= (dyBh < sAh) ? dyBh[6:0] : Ah;
      rB0    <= dy_q[16] ? (7'd0 - dy_q[6:0]) : 7'd0;
      nbA_q  <= (Aw + 7'd7) >> 3;
      nbB_q  <= (Bw + 7'd7) >> 3;
      lmA_q  <= lastmask(Aw);
      lmB_q  <= lastmask(Bw);
      boxA_q <= (Ast == 4'd0);
      boxB_q <= (Bst == 4'd0);
      stB_q  <= Bst;
      rbA    <= Amp;
      rbB    <= Bmp;
      mcnt   <= Ast;
      state  <= S_MULA;
    end
    // row pointer = mask pointer + first row * stride, by repeated addition
    S_MULA: if (mcnt == 4'd0) begin mcnt <= stB_q; state <= S_MULB; end
            else begin rbA <= rbA + {17'd0, yA}; mcnt <= mcnt - 4'd1; end
    S_MULB: if (mcnt == 4'd0) state <= S_ROW;
            else begin rbB <= rbB + {17'd0, rB0}; mcnt <= mcnt - 4'd1; end

    S_ROW: if (yA == yEnd) state <= S_ADV;          // band exhausted: no hit
           else begin
             rA <= 64'd0; rB <= 64'd0; k <= 4'd0; shc <= sh; fp <= rbA; state <= S_LA;
           end

    S_LA: if (k == nbA_q) begin k <= 4'd0; fp <= rbB; state <= S_LB; end
          else if (boxA_q) begin rA[8*(7-k[2:0]) +: 8] <= mA; k <= k + 4'd1; end
          else begin ret <= S_LA_B; state <= S_FB; end
    S_LA_B: begin
      rA[8*(7-k[2:0]) +: 8] <= fb_byte & mA;
      k <= k + 4'd1; fp <= fp + 24'd1; state <= S_LA;
    end

    S_LB: if (k == nbB_q) state <= S_SH;
          else if (boxB_q) begin rB[8*(7-k[2:0]) +: 8] <= mB; k <= k + 4'd1; end
          else begin ret <= S_LB_B; state <= S_FB; end
    S_LB_B: begin
      rB[8*(7-k[2:0]) +: 8] <= fb_byte & mB;
      k <= k + 4'd1; fp <= fp + 24'd1; state <= S_LB;
    end

    S_SH: if (shc >= 6'd8) begin
            if (rightB) rB <= rB >> 8; else rA <= rA >> 8;
            shc <= shc - 6'd8;
          end else if (shc != 6'd0) begin
            if (rightB) rB <= rB >> 1; else rA <= rA >> 1;
            shc <= shc - 6'd1;
          end else state <= S_AND;

    S_AND:  begin rA <= rA & rB; state <= S_TEST; end
    S_TEST: if (rA == 64'd0) begin
              yA <= yA + 7'd1; rbA <= rbA + {20'd0, Ast}; rbB <= rbB + {20'd0, stB_q};
              state <= S_ROW;
            end else begin s <= 7'd0; state <= S_CLZ; end
    S_CLZ:  if (rA == 64'd0) state <= S_REC;
            else begin rA <= rA >> 1; s <= s + 7'd1; end

    S_REC: if (count == 7'd64) begin ovf <= 1'b1; state <= S_FIN; end
           else begin t <= 3'd0; state <= S_WR; end
    S_WR: begin
      res_we   <= 1'b1;
      res_addr <= resptr;
      case (t)
        3'd0: res_data <= {1'b0, i};
        3'd1: res_data <= {1'b0, j};
        3'd2: res_data <= cx[7:0];
        3'd3: res_data <= cx[15:8];
        3'd4: res_data <= cy[7:0];
        default: res_data <= cy[15:8];
      endcase
      resptr <= resptr + 9'd1;
      if (t == 3'd5) begin count <= count + 7'd1; state <= S_ADV; end
      else t <= t + 3'd1;
    end
    S_ADV: if (j + 7'd1 == n) begin i <= i + 7'd1; state <= S_PI; end
           else begin j <= j + 7'd1; state <= S_PJ; end

    // ---------------------------------------------------------------- finish
    S_FIN:  begin res_we <= 1'b1; res_addr <= 9'd0; res_data <= {1'b0, count}; state <= S_FIN2; end
    S_FIN2: begin
      res_we   <= 1'b1;
      res_addr <= 9'd1;
      res_data <= {7'd0, ovf};
      busy     <= 1'b0;
      done     <= 1'b1;
      state    <= S_IDLE;
    end
    default: state <= S_IDLE;
  endcase
end

endmodule
