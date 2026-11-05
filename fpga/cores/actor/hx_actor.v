`timescale 1ns / 1ps
// ============================================================
//  hx_actor.v -- HX-422 actor engine (T14): depth sort (or a shuffle, or
//  slot order), per-line fair flicker, the OAM image, and pixel collision
//  for 128 actors.
//
//  The definition is the C golden model, ref/actor_ref.h: every byte of the
//  OAM image and the results must match it. Design: docs/actor-engine.md.
//
//  One GO runs, in order:
//    1. Copy the table into the engine's own RAM, one 16-bit word a clock
//       (1,024 clocks, about 11 us), then `taken`: the 65816 may edit the
//       table again while the rest runs from the copy.
//    2. Load: walk the 128 copied slots (16-bit reads), and for each active
//       one fetch its frame descriptor's header (bytes 0-6) from the second
//       bus. Everything the engine needs later goes into per-slot stores.
//    3. Rank: the drawn ("eligible") actors are ranked front first by
//       counting, for each, the actors that go in front of it (n^2 clocks:
//       128 actors = 16,384 clocks). No comparison network.
//    4. Line counts as a difference list: each sprite adds +1 sprite and +w/8
//       slivers on its first row and takes them off after its last (a sprite
//       wrapping past row 255 starts the count at row 0 instead). The walk
//       down rows 0-223 keeps the running sum.
//    5. Leave out: on a row over 32 sprites or 34 slivers, scan the order
//       for the candidate left out least recently (largest counter - stamp,
//       ties further back), leave it (or its whole flicker group) out, take
//       its counts off this row and undo its entries further down, repeat.
//    6. Stamps: inactive slots get the counter; the rest are clamped to at
//       most 32768 behind.
//    7. OAM: a kept locked actor at its slot's entry, the other kept actors
//       in order in the entries left, the rest hidden; the high table is
//       packed as it goes. The image becomes the newest complete one.
//  The sort mode (options bits 4-3): depth sorts by ground y; shuffle by a
//  random 16 bits per slot (a xorshift stepped once per slot, every GO) and
//  leaves out the largest; direct locks every actor and skips the sort and
//  the leave-out (steps 3-5).
//    8. Collide (hx_ae_sweep.v): rank the colliders by box top, sweep, then
//       write the results header. The results become the newest complete.
//
//  Two parameters leave parts out (rev 0.52). COLLIDE = 0 builds no
//  collision: no sweep, its stores or the results RAM; a run is steps 1-7,
//  then the results header alone (frame, no contacts, the flags, actors
//  drawn), exactly as option bit 2 gives with COLLIDE = 1, and every result
//  byte past the header reads 0. MODES = 0 builds only the depth sort: the
//  mode bits are ignored and locked actors still keep their entries.
//
//  OAM and results are each double-buffered. The SNES side reads the
//  buffer chosen at its last latch pulse (vblank for OAM); a run always
//  writes the other one, and a newest-complete image that a run starts to
//  overwrite falls back to the one being read, so a late GO repeats the
//  previous frame instead of tearing.
//
//  Second-bus port: hold b2_req and b2_addr until b2_ack (one clock, with
//  the byte), as hx_sram2's mixer and copier ports.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_actor #(
  parameter COLLIDE = 1,             // 0: no collision, the results header only
  parameter MODES   = 1              // 0: the depth sort only
) (
  input             clk,
  input             rst,

  // ---- the 65816's side ----
  input             tbl_we,          // one byte into the actor table
  input      [10:0] tbl_addr,
  input       [7:0] tbl_data,
  input      [10:0] tbl_raddr,       // the 65816 reading its table back (any time but
  output      [7:0] tbl_rdata,       //   GO to taken, when the copy owns the read port)
  input      [15:0] cam_x,
  input      [15:0] cam_y,
  input       [7:0] obsel,           // what the game wrote to $2101
  input       [7:0] opts,            // bit 0: count on-screen slivers only; bit 1: collide on 2x2 cells;
                                     //   bit 2: no collision (every collide byte read as 0);
                                     //   bits 4-3: sort mode, 0 depth, 1 shuffle, 2-3 direct
  input             go,              // one clock; ignored while busy
  input             clear,           // one clock, idle only: stamps 0, frame 0, the shuffle reseeded,
  input      [15:0] clear_drops,     //   leave-out counter = clear_drops
  output            busy,
  output reg        taken,           // the copy is done: the table may change
  output reg        oam_done,        // one clock: a new OAM image is complete
  output reg        res_done,        // one clock: new results are complete
  output reg [15:0] frame,

  // ---- readout (newest complete buffer at the last latch) ----
  input             oam_latch,
  input       [9:0] oam_raddr,
  output      [7:0] oam_rdata,
  input             res_latch,
  input      [10:0] res_raddr,
  output      [7:0] res_rdata,

  // ---- the second bus ----
  output            b2_req,
  output     [18:0] b2_addr,
  input             b2_ack,
  input       [7:0] b2_rdata
);

// ---- OBSEL sizes (bits 7-5), small and large ----------------------------------
function [6:0] spr_w;
  input [2:0] o;
  input       lg;
  case ({o, lg})
    4'b0001: spr_w = 7'd16;  4'b0011: spr_w = 7'd32;  4'b0101: spr_w = 7'd64;
    4'b0110: spr_w = 7'd16;  4'b0111: spr_w = 7'd32;
    4'b1000: spr_w = 7'd16;  4'b1001: spr_w = 7'd64;
    4'b1010: spr_w = 7'd32;  4'b1011: spr_w = 7'd64;
    4'b1100: spr_w = 7'd16;  4'b1101: spr_w = 7'd32;
    4'b1110: spr_w = 7'd16;  4'b1111: spr_w = 7'd32;
    default: spr_w = 7'd8;
  endcase
endfunction

function [6:0] spr_h;
  input [2:0] o;
  input       lg;
  case ({o, lg})
    4'b0001: spr_h = 7'd16;  4'b0011: spr_h = 7'd32;  4'b0101: spr_h = 7'd64;
    4'b0110: spr_h = 7'd16;  4'b0111: spr_h = 7'd32;
    4'b1000: spr_h = 7'd16;  4'b1001: spr_h = 7'd64;
    4'b1010: spr_h = 7'd32;  4'b1011: spr_h = 7'd64;
    4'b1100: spr_h = 7'd32;  4'b1101: spr_h = 7'd64;
    4'b1110: spr_h = 7'd32;  4'b1111: spr_h = 7'd32;
    default: spr_h = 7'd8;
  endcase
endfunction

// ---- states ---------------------------------------------------------------------
localparam [5:0]
  S_IDLE = 6'd0,  S_CLR  = 6'd1,  S_LT   = 6'd2,  S_LD   = 6'd3,  S_LC1  = 6'd4,
  S_LC2  = 6'd5,  S_LC3  = 6'd6,  S_LW1  = 6'd7,  S_LW2  = 6'd8,  S_LNX  = 6'd9,
  S_XC   = 6'd10, S_X0   = 6'd11, S_X1   = 6'd12, S_X2   = 6'd13, S_DC   = 6'd14,
  S_DB0  = 6'd15, S_DB1  = 6'd16, S_DB2  = 6'd17, S_DBA  = 6'd18, S_DBB  = 6'd19,
  S_DBN  = 6'd20, S_RMWR = 6'd21, S_RMWW = 6'd22, S_DW0  = 6'd23, S_DW1  = 6'd24,
  S_DWC  = 6'd25, S_SC   = 6'd26, S_SCE  = 6'd27, S_R1A  = 6'd28, S_R1B  = 6'd29,
  S_RG0  = 6'd30, S_RG1  = 6'd31, S_RG2  = 6'd32, S_RDO  = 6'd33, S_RA   = 6'd34,
  S_RB   = 6'd35, S_RN   = 6'd36, S_ST0  = 6'd37, S_ST1  = 6'd38, S_OB0  = 6'd39,
  S_OB1  = 6'd40, S_OB2  = 6'd41, S_OBW  = 6'd42, S_SWGO = 6'd43, S_SWW  = 6'd44,
  S_HD   = 6'd45, S_HDE  = 6'd46, S_ST2  = 6'd47, S_CP   = 6'd48, S_XP   = 6'd49,
  S_OBL  = 6'd50;

reg [5:0] state, rmw_ret;
assign busy = (state != S_IDLE);

// ---- registers latched at GO -----------------------------------------------------
reg [15:0] cx_l, cy_l;
reg  [7:0] obsel_l, opts_l;
wire [2:0] osz = obsel_l[7:5];
wire       m_shuf = (MODES != 0) && (opts_l[4:3] == 2'b01);
wire       m_dir  = (MODES != 0) && opts_l[4];

// ---- the shuffle's numbers: 16-bit xorshift (7, 9, 8) --------------------------------
localparam [15:0] RNG_SEED = 16'hACE1;
reg  [15:0] rng;
wire [15:0] rng_a  = rng ^ {rng[8:0], 7'd0};
wire [15:0] rng_b  = rng_a ^ {9'd0, rng_a[15:9]};
wire [15:0] rng_nx = rng_b ^ {rng_b[7:0], 8'd0};

// ---- buffers ------------------------------------------------------------------
reg oam_rsel = 1'b0, oam_new = 1'b0, oam_wb = 1'b1;
reg res_rsel = 1'b0, res_new = 1'b0, res_wb = 1'b1;
wire go_ok = go & (state == S_IDLE) & ~rst;
// a run overwrites ~rsel; if that was the newest complete, the newest is now rsel
wire oam_new_nx = (go_ok && oam_new == ~oam_rsel) ? oam_rsel : oam_new;
wire res_new_nx = (go_ok && res_new == ~res_rsel) ? res_rsel : res_new;

// ---- loop counters and scratch -------------------------------------------------------
reg  [6:0]  i;                 // slot
reg  [3:0]  k;
reg  [7:0]  n_e, n_c;          // eligible, colliders
reg  [7:0]  p, q, gq, pos, ndrop;
reg  [7:0]  L;                 // screen row in the walk
reg  [2:0]  t;

// table words for the slot being loaded
reg  [15:0] tx, ty, tz;
reg  [18:0] tfp;
reg  [7:0]  tfl, tcm, to2, to3;
reg  [2:0]  tlay;
reg  [6:0]  tb14;
reg  [7:0]  d0, d1, d2, d3, d4, d5, d6;   // descriptor header

// derived
reg  [15:0] gx, gy, sx, sy, bx, by;
reg  [6:0]  sw, sh, wc, hc;
reg         elig;
reg  [3:0]  sliv;
wire        t_act = tfl[7];
wire        t_col = (COLLIDE != 0) & tfl[7] & (tcm != 8'd0) & ~opts_l[2];   // option bit 2: nobody collides

// ---- the table: two byte banks so the copy reads 16-bit words --------------------------
reg  [10:0] ca;                // copy address; word ca-1 is written as word ca is read
wire [7:0] tlo_q, thi_q;
// the read port: the copy while it runs, otherwise the 65816
wire [9:0] tbl_ra = (state == S_CP) ? ca[9:0] : tbl_raddr[10:1];
reg        tbl_rb;
always @(posedge clk) tbl_rb <= tbl_raddr[0];
assign tbl_rdata = tbl_rb ? thi_q : tlo_q;
hx_ae_sdp #(.W(8), .AW(10)) u_tlo (.clk(clk), .we(tbl_we & ~tbl_addr[0]), .wa(tbl_addr[10:1]),
  .wd(tbl_data), .ra(tbl_ra), .rd(tlo_q));
hx_ae_sdp #(.W(8), .AW(10)) u_thi (.clk(clk), .we(tbl_we & tbl_addr[0]), .wa(tbl_addr[10:1]),
  .wd(tbl_data), .ra(tbl_ra), .rd(thi_q));
// the engine's copy, which the load reads
wire [15:0] tw;
hx_ae_sdp #(.W(16), .AW(10)) u_tcp (.clk(clk), .we((state == S_CP) && (ca != 11'd0)), .wa(ca[9:0] - 10'd1),
  .wd({thi_q, tlo_q}), .ra({i, k[2:0]}), .rd(tw));

// ---- per-slot draw store: {act, s[7:0], sx[8:0], large, pinned, fg[5:0], sliv[3:0], oam2, oam3} --
reg         drw_we;
reg  [6:0]  drw_ra;
wire [45:0] drw_q;
wire [45:0] drw_wd = {t_act, sy[7:0], sx[8:0], tb14[0], tfl[5], tb14[6:1], sliv, to2, to3};
hx_ae_sdp #(.W(46), .AW(7)) u_drw (.clk(clk), .we(drw_we), .wa(i), .wd(drw_wd), .ra(drw_ra), .rd(drw_q));
wire        q_act = drw_q[45];
wire [7:0]  q_s   = drw_q[44:37];
wire [8:0]  q_sx  = drw_q[36:28];
wire        q_lg  = drw_q[27];
wire        q_pin = drw_q[26];
wire [5:0]  q_fg  = drw_q[25:20];
wire [3:0]  q_sl  = drw_q[19:16];
wire [7:0]  q_o2  = drw_q[15:8];
wire [7:0]  q_o3  = drw_q[7:0];
wire [6:0]  q_h   = spr_h(osz, q_lg);

// ---- sweep stores, written by the load ------------------------------------------------
// pair side {box x, w, layer, mask}; fetch side {box y, h, mask address, stride, w, box only}
wire [15:0] bx_px = tx + {{8{d3[7]}}, d3};   // collision box top-left, pixels
wire [15:0] by_px = ty + {{8{d4[7]}}, d4};
wire [33:0] pp_wd = {bx, wc, tlay, tcm};
wire [53:0] pf_wd = {by, hc, tfp + 19'd8, d2[3:0], wc, (d2[3:0] == 4'd0)};
wire [6:0]  pp_ra, pf_ra;
wire [33:0] pp_q;
wire [53:0] pf_q;

// ---- lists: [0..127] eligible {slot, key}, [128..255] colliders {slot, 00, box y} ------
reg         el_we;
reg  [7:0]  el_wa;
reg  [24:0] el_wd;
reg  [7:0]  el_ra;
wire [24:0] el_q;
hx_ae_sdp #(.W(25), .AW(8)) u_el (.clk(clk), .we(el_we), .wa(el_wa), .wd(el_wd), .ra(el_ra), .rd(el_q));

// ---- order: [0..127] draw order, [128..255] colliders by box top: {key 17:16, slot, key 15:0}
// (the sort's middle pass uses the half not yet written, so it carries the whole key) ----
reg         od_we;
reg  [7:0]  od_wa;
reg  [24:0] od_wd;
reg  [7:0]  od_ra;
wire [24:0] od_q;
wire [6:0]  sw_co_ra;
hx_ae_sdp #(.W(25), .AW(8)) u_od (.clk(clk), .we(od_we), .wa(od_wa), .wd(od_wd), .ra(od_ra), .rd(od_q));

// ---- leave-out stamps ----------------------------------------------------------------
reg         st_we;
reg  [6:0]  st_wa;
reg  [15:0] st_wd;
reg  [6:0]  st_ra;
wire [15:0] st_q;
hx_ae_sdp #(.W(16), .AW(7)) u_st (.clk(clk), .we(st_we), .wa(st_wa), .wd(st_wd), .ra(st_ra), .rd(st_q));

// ---- line differences: {sprites signed 9, slivers signed 12} --------------------------
reg         dl_we;
reg  [7:0]  dl_wa;
reg  [20:0] dl_wd;
reg  [7:0]  dl_ra;
wire [20:0] dl_q;
hx_ae_sdp #(.W(21), .AW(8)) u_dl (.clk(clk), .we(dl_we), .wa(dl_wa), .wd(dl_wd), .ra(dl_ra), .rd(dl_q));

// ---- OAM images ------------------------------------------------------------------------
reg         om_we;
reg  [9:0]  om_wa;
reg  [7:0]  om_wd;
hx_ae_sdp #(.W(8), .AW(11)) u_om (.clk(clk), .we(om_we), .wa({oam_wb, om_wa}), .wd(om_wd),
  .ra({oam_rsel, oam_raddr}), .rd(oam_rdata));

// ---- results (port A: the engine, port B: the SNES) ----------------------------------------
reg         hd_we;
reg  [10:0] hd_a;
reg  [7:0]  hd_d;
wire        sw_res_we;
wire [10:0] sw_res_a;
wire [7:0]  sw_res_d;
wire [7:0]  res_qa;
wire        in_sweep = (state == S_SWW);

// ---- the sweep ------------------------------------------------------------------------
reg         sw_start;
wire        sw_done, sw_ovf;
wire [8:0]  sw_listed;
wire        sw_b2_req;
wire [18:0] sw_b2_addr;
wire [6:0]  sw_pp_ra, sw_pf_ra;

generate if (COLLIDE != 0) begin : g_col
hx_ae_sdp #(.W(34), .AW(7)) u_pp (.clk(clk), .we(drw_we), .wa(i), .wd(pp_wd), .ra(pp_ra), .rd(pp_q));
hx_ae_sdp #(.W(54), .AW(7)) u_pf (.clk(clk), .we(drw_we), .wa(i), .wd(pf_wd), .ra(pf_ra), .rd(pf_q));
hx_ae_tdp #(.W(8), .AW(12)) u_res (.clk(clk),
  .we_a(in_sweep ? sw_res_we : hd_we),
  .a_a({res_wb, in_sweep ? sw_res_a : hd_a}),
  .d_a(in_sweep ? sw_res_d : hd_d), .q_a(res_qa),
  .a_b({res_rsel, res_raddr}), .q_b(res_rdata));
hx_ae_sweep u_sweep (
  .clk(clk), .rst(rst), .start(sw_start), .n_c(n_c), .coarse(opts_l[1]),

  .done(sw_done), .listed(sw_listed), .overflow(sw_ovf),
  .co_ra(sw_co_ra), .co_rd(od_q[22:0]),
  .pp_ra(sw_pp_ra), .pp_rd(pp_q), .pf_ra(sw_pf_ra), .pf_rd(pf_q),
  .res_we(sw_res_we), .res_a(sw_res_a), .res_wd(sw_res_d), .res_rd(res_qa),
  .b2_req(sw_b2_req), .b2_addr(sw_b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata)
);
end else begin : g_nocol
// no collision: the 8-byte header, a buffer each side, in a 16-byte block RAM
// (rev 0.55; it was 128 registers and a 16-to-1 mux), read with the same one
// clock of latency; every other result byte is 0
wire [7:0] hq;
reg        hz = 1'b1;        // this read is past the header: 0
always @(posedge clk) hz <= (res_raddr[10:3] != 8'd0);
hx_ae_sdp #(.W(8), .AW(4)) u_hd (.clk(clk), .we(hd_we), .wa({res_wb, hd_a[2:0]}), .wd(hd_d),
  .ra({res_rsel, res_raddr[2:0]}), .rd(hq));
assign res_rdata  = hz ? 8'd0 : hq;
assign res_qa     = 8'd0;
assign pp_q       = 34'd0;
assign pf_q       = 54'd0;
assign sw_done    = 1'b0;
assign sw_ovf     = 1'b0;
assign sw_listed  = 9'd0;
assign sw_b2_req  = 1'b0;
assign sw_b2_addr = 19'd0;
assign sw_co_ra   = 7'd0;
assign sw_pp_ra   = 7'd0;
assign sw_pf_ra   = 7'd0;
assign sw_res_we  = 1'b0;
assign sw_res_a   = 11'd0;
assign sw_res_d   = 8'd0;
end endgenerate
assign pp_ra = sw_pp_ra;
assign pf_ra = sw_pf_ra;

// ---- second bus: the load's header reads, then the sweep's rows ------------------------
wire ld_req = (state == S_LD);
assign b2_req  = ld_req | sw_b2_req;
assign b2_addr = ld_req ? (tfp + {16'd0, k[2:0]}) : sw_b2_addr;

// ---- draw state ------------------------------------------------------------------------
// Per-slot flags in block RAM (rev 0.55), not 192 registers and their 128-to-1
// read muxes. Every place that asks whether a slot is kept also reads its
// draw store at that slot on that clock, so {kept, locked} sit in a RAM read
// at the same address (drw_ra), and arrive with drw_q. The OAM build's first
// test needs kept-and-locked before it reads the store: a second RAM holds
// that bit, read a step ahead (kl_ra). The flicker groups' pinned bits are a
// 64 x 1 RAM read at the slot's group as the scan's second stage has it, so
// the bit arrives in the third, where the candidate is decided. Cleared
// during the copy. No clocks added.
reg         kf_we;
reg  [6:0]  kf_wa;
reg  [1:0]  kf_wd;
wire [1:0]  kf_q;
hx_ae_sdp #(.W(2), .AW(7)) u_kf (.clk(clk), .we(kf_we), .wa(kf_wa), .wd(kf_wd), .ra(drw_ra), .rd(kf_q));
wire        q_kept = kf_q[1];
wire        q_lkd  = kf_q[0];  // locked (every slot in direct mode)
reg  [6:0]  kl_ra;
wire        kl_q;
hx_ae_sdp #(.W(1), .AW(7)) u_kl (.clk(clk), .we(kf_we), .wa(kf_wa), .wd(kf_wd[1] & kf_wd[0]), .ra(kl_ra), .rd(kl_q));
wire        ob_lk = kl_q;      // the slot at pos is kept and locked
reg         gp_we;
reg  [5:0]  gp_wa;
reg         gp_wd;
wire        gp_q;
hx_ae_sdp #(.W(1), .AW(6)) u_gp (.clk(clk), .we(gp_we), .wa(gp_wa), .wd(gp_wd), .ra(q_fg), .rd(gp_q));
reg [15:0]  drops;
reg         pinned_over;
reg  [9:0]  cur_spr;           // running counts on row L (never negative)
reg [11:0]  cur_sl;
reg  [9:0]  init_spr;          // sprites wrapping onto row 0
reg [11:0]  init_sl;

// one entry being added or removed
reg  [6:0]  rk;
reg  [7:0]  es;
reg  [6:0]  eh;
reg  [3:0]  esl;
wire [8:0]  esum = {1'b0, es} + {2'd0, eh};
wire        e_cov = ((L - es) < {1'b0, eh});          // (L - s) & 255 < h

// difference RMW
reg  [7:0]  rmw_a;
reg         rmw_sub;
wire [8:0]  dsp_in = dl_q[20:12];
wire [11:0] dsl_in = dl_q[11:0];
wire [8:0]  dsp_out = rmw_sub ? dsp_in - 9'd1 : dsp_in + 9'd1;
wire [11:0] dsl_out = rmw_sub ? dsl_in - {8'd0, esl} : dsl_in + {8'd0, esl};

// sort: stable radix, two passes of 9 bits through 512 bucket counts. Each pass clears
// the counts, counts the digits, turns them into start positions, then scatters. Ties
// keep list (slot) order, as the rank sort before it did.
//   draw (rk_m 0):      el[0] -> od[1] -> od[0], key descending
//   colliders (rk_m 1): el[1] -> el[0] -> od[1], box y ascending, signed
reg         rk_mr;             // 0: draw order, 1: colliders by box top
wire        rk_m = (COLLIDE != 0) & rk_mr;   // no collider: never, so its sort's paths go
reg         xp;                // pass: 0 low digit, 1 high
reg         xs;                // 0 counting, 1 scattering
reg  [9:0]  xb;                // bucket (clear, prefix)
reg  [7:0]  xe;                // element
reg  [7:0]  xsum;
reg  [8:0]  xd;
reg  [6:0]  xslot;
reg  [17:0] xkey;
wire [7:0]  rk_n = rk_m ? n_c : n_e;
wire        x_src_od = ~rk_m & xp;
wire        x_dst_od = ~(rk_m & ~xp);
wire        x_dst_b  = ~(rk_m ^ xp);
wire [6:0]  xq_slot = x_src_od ? od_q[22:16] : el_q[24:18];
wire [17:0] xq_key  = x_src_od ? {od_q[24:23], od_q[15:0]} : el_q[17:0];
wire [17:0] xq_skey = rk_m ? {2'b00, xq_key[15:0] ^ 16'h8000} : ~xq_key;
wire [8:0]  xq_dig  = xp ? xq_skey[17:9] : xq_skey[8:0];
reg         bk_we;
reg  [8:0]  bk_wa;
reg  [7:0]  bk_wd;
wire [8:0]  bk_ra = (state == S_XP) ? xb[8:0] : xq_dig;
wire [7:0]  bk_q;
hx_ae_sdp #(.W(8), .AW(9)) u_bk (.clk(clk), .we(bk_we), .wa(bk_wa), .wd(bk_wd), .ra(bk_ra), .rd(bk_q));

// scan
reg         sv1, sv2, sv3;
reg  [7:0]  sp;
reg  [6:0]  sslot2, sslot3;
reg  [15:0] skey2;
reg         scand3;
reg  [15:0] sage3;
reg  [5:0]  sfg3;
reg         bvalid;
reg  [6:0]  best;
reg  [15:0] bage;
reg  [5:0]  bfg;
reg         rmode;
wire [7:0]  sc_ds = L - q_s;
wire        sc_cand = q_kept & (sc_ds < {1'b0, q_h}) & ~q_pin;   // and its group not pinned: gp_q, a stage on

// OAM build
reg  [6:0]  ob_slot;
reg         ob_lkd;
reg  [7:0]  ob_x, ob_y, ob_2, ob_3;
reg  [7:0]  hacc;

// stamps pass
reg         st_act;
reg  [15:0] st_back;

// ---- read address muxes ----------------------------------------------------------------
always @* begin
  drw_ra = i;
  case (state)
    S_DB1, S_RG1: drw_ra = el_q[24:18];
    S_SC:         drw_ra = od_q[22:16];
    S_R1A:        drw_ra = best;
    S_OB1:        drw_ra = od_q[22:16];
    S_OBL:        drw_ra = pos[6:0];
    default:      drw_ra = i;
  endcase
  st_ra = (state == S_SC) ? od_q[22:16] : i;
  case (state)
    S_X0:    el_ra = {rk_m & ~xp, xe[6:0]};
    S_DB0:   el_ra = {1'b0, q[6:0]};
    S_RG0:   el_ra = {1'b0, gq[6:0]};
    default: el_ra = {1'b0, q[6:0]};
  endcase
  case (state)
    S_SC:    od_ra = {1'b0, sp[6:0]};
    S_OB0:   od_ra = {1'b0, p[6:0]};
    S_SWW:   od_ra = {1'b1, sw_co_ra};
    S_X0:    od_ra = {1'b1, xe[6:0]};
    default: od_ra = {1'b0, p[6:0]};
  endcase
  dl_ra = (state == S_RMWR) ? rmw_a : L;
  // the OAM build's next slot: 0 from the stamps, pos + 1 as an entry ends
  kl_ra = (state == S_ST2) ? 7'd0 : (state == S_OBW) ? pos[6:0] + 7'd1 : pos[6:0];
end

// ---- the engine ----------------------------------------------------------------------
always @(posedge clk) begin
  drw_we   <= 1'b0;
  el_we    <= 1'b0;
  od_we    <= 1'b0;
  bk_we    <= 1'b0;
  st_we    <= 1'b0;
  dl_we    <= 1'b0;
  om_we    <= 1'b0;
  hd_we    <= 1'b0;
  kf_we    <= 1'b0;
  gp_we    <= 1'b0;
  oam_done <= 1'b0;
  res_done <= 1'b0;
  sw_start <= 1'b0;

  if (oam_latch) oam_rsel <= oam_new_nx;
  if (res_latch) res_rsel <= res_new_nx;
  oam_new <= oam_new_nx;
  res_new <= res_new_nx;

  if (rst) begin
    state <= S_IDLE;
    taken <= 1'b1;
    frame <= 16'd0;
    drops <= 16'd0;
    rng   <= RNG_SEED;
  end else
  case (state)
    // ---------------------------------------------------------------- control
    S_IDLE: begin
      if (clear) begin
        frame <= 16'd0;
        drops <= clear_drops;
        rng   <= RNG_SEED;
        i     <= 7'd0;
        state <= S_CLR;
      end else if (go) begin
        cx_l    <= cam_x;
        cy_l    <= cam_y;
        obsel_l <= obsel;
        opts_l  <= opts;
        frame   <= frame + 16'd1;
        taken   <= 1'b0;
        oam_wb  <= ~oam_rsel;
        res_wb  <= ~res_rsel;
        i       <= 7'd0;
        k       <= 4'd0;
        n_e     <= 8'd0;
        n_c     <= 8'd0;
        ndrop   <= 8'd0;
        pinned_over <= 1'b0;
        ca      <= 11'd0;
        state   <= S_CP;
      end
    end
    S_CP: begin                      // u_tcp writes word ca-1 this clock
      ca <= ca + 11'd1;
      if (ca < 11'd64) begin gp_we <= 1'b1; gp_wa <= ca[5:0]; gp_wd <= 1'b0; end   // no group pinned yet
      if (ca == 11'd1024) begin
        taken <= 1'b1;
        state <= S_LT;
      end
    end
    S_CLR: begin
      st_we <= 1'b1; st_wa <= i; st_wd <= 16'd0;
      i <= i + 7'd1;
      if (i == 7'd127) state <= S_IDLE;
    end

    // ------------------------------------------------------------------ load
    // table words k = 0..7 issue on consecutive clocks; word k-1 arrives with k
    S_LT: begin
      case (k)
        4'd1: tx <= tw;
        4'd2: ty <= tw;
        4'd3: tfp[15:0] <= tw;
        4'd4: begin tfp[18:16] <= tw[2:0]; tfl <= tw[15:8]; end
        4'd5: begin tlay <= tw[2:0]; tcm <= tw[15:8]; end
        4'd6: tz <= tw;
        4'd7: begin to2 <= tw[7:0]; to3 <= tw[15:8]; end
        4'd8: tb14 <= tw[6:0];
        default: ;
      endcase
      if (k == 4'd8) begin
        k <= 4'd0;
        state <= t_act ? S_LD : S_LC1;
      end else k <= k + 4'd1;
    end
    S_LD: if (b2_ack) begin
      case (k[2:0])
        3'd0: d0 <= b2_rdata;
        3'd1: d1 <= b2_rdata;
        3'd2: d2 <= b2_rdata;
        3'd3: d3 <= b2_rdata;
        3'd4: d4 <= b2_rdata;
        3'd5: d5 <= b2_rdata;
        default: d6 <= b2_rdata;
      endcase
      if (k == 4'd6) state <= S_LC1;
      k <= k + 4'd1;
    end
    S_LC1: begin
      gx <= tx - (tfl[4] ? 16'd0 : cx_l);
      gy <= ty - (tfl[4] ? 16'd0 : cy_l);
      bx <= opts_l[1] ? {bx_px[15], bx_px[15:1]} : bx_px;   // 2x2 cells: floor(/2)
      by <= opts_l[1] ? {by_px[15], by_px[15:1]} : by_px;
      wc <= (d0 > 8'd64) ? 7'd64 : d0[6:0];
      hc <= (d1 > 8'd64) ? 7'd64 : d1[6:0];
      sw <= spr_w(osz, tb14[0]);
      sh <= spr_h(osz, tb14[0]);
      state <= S_LC2;
    end
    S_LC2: begin
      sx <= gx + {{8{d5[7]}}, d5};
      sy <= gy - tz + {{8{d6[7]}}, d6};
      state <= S_LC3;
    end
    S_LC3: begin : lc3
      reg [3:0]  n8, cut, rc;
      reg [15:0] nx, r263;
      n8   = sw[6:3];
      nx   = 16'd0 - sx;
      cut  = nx[6:3];
      r263 = 16'd263 - sx;
      rc   = (r263[15:3] < {9'd0, n8}) ? r263[6:3] : n8;
      elig <= t_act & ~tfl[6]
            & ($signed(sx) > -$signed({9'd0, sw})) & ($signed(sx) < $signed(16'd256))
            & ($signed(sy) > -$signed({9'd0, sh})) & ($signed(sy) < $signed(16'd224));
      sliv <= ~opts_l[0] ? n8 : sx[15] ? (n8 - cut) : rc;
      state <= S_LW1;
    end
    S_LW1: begin
      drw_we <= 1'b1;                // also the sweep stores, at slot i
      kf_we <= 1'b1; kf_wa <= i; kf_wd <= {elig, tfl[2] | m_dir};   // kept, locked
      rng      <= rng_nx;            // every slot, every mode
      if (elig) begin
        el_we <= 1'b1;
        el_wa <= {1'b0, n_e[6:0]};
        el_wd <= {i, tfl[1:0], m_shuf ? rng_nx : (gy ^ 16'h8000)};
        n_e   <= n_e + 8'd1;
        if (tfl[5] && tb14[6:1] != 6'd0) begin gp_we <= 1'b1; gp_wa <= tb14[6:1]; gp_wd <= 1'b1; end
      end
      state <= S_LW2;
    end
    S_LW2: begin
      if (t_col) begin
        el_we <= 1'b1;
        el_wa <= {1'b1, n_c[6:0]};
        el_wd <= {i, 2'b00, by};
        n_c   <= n_c + 8'd1;
      end
      state <= S_LNX;
    end
    S_LNX: begin
      if (i == 7'd127) begin
        rk_mr <= 1'b0;
        xp    <= 1'b0;
        xb    <= 10'd0;
        i     <= 7'd0;
        state <= m_dir ? S_ST0 : S_XC;   // direct: no order, nothing left out
      end else begin
        i <= i + 7'd1;
        k <= 4'd0;
        state <= S_LT;
      end
    end

    // ------------------------------------------------------------------ sort
    S_XC: if (rk_n == 8'd0) begin                // nothing to sort
            if (rk_m) state <= S_SWGO;
            else begin q <= 8'd0; state <= S_DC; end
          end else begin
            bk_we <= 1'b1; bk_wa <= xb[8:0]; bk_wd <= 8'd0;
            xb <= xb + 10'd1;
            if (xb == 10'd511) begin xe <= 8'd0; xs <= 1'b0; state <= S_X0; end
          end
    S_X0: if (xe == rk_n) begin
            if (!xs) begin xb <= 10'd0; xsum <= 8'd0; state <= S_XP; end
            else if (!xp) begin xp <= 1'b1; xb <= 10'd0; state <= S_XC; end
            else if (rk_m) state <= S_SWGO;
            else begin q <= 8'd0; state <= S_DC; end
          end else state <= S_X1;
    S_X1: begin                                  // the element is here; read its bucket
      xd <= xq_dig; xslot <= xq_slot; xkey <= xq_key;
      state <= S_X2;
    end
    S_X2: begin
      bk_we <= 1'b1; bk_wa <= xd; bk_wd <= bk_q + 8'd1;
      if (xs) begin
        if (x_dst_od) begin
          od_we <= 1'b1; od_wa <= {x_dst_b, bk_q[6:0]}; od_wd <= {xkey[17:16], xslot, xkey[15:0]};
        end else begin
          el_we <= 1'b1; el_wa <= {x_dst_b, bk_q[6:0]}; el_wd <= {xslot, xkey};
        end
      end
      xe <= xe + 8'd1;
      state <= S_X0;
    end
    S_XP: begin                                  // counts -> start positions, a bucket a clock
      if (xb != 10'd0) begin
        bk_we <= 1'b1; bk_wa <= xb[8:0] - 9'd1; bk_wd <= xsum;
        xsum  <= xsum + bk_q;
      end
      xb <= xb + 10'd1;
      if (xb == 10'd512) begin xe <= 8'd0; xs <= 1'b1; state <= S_X0; end
    end

    // -------------------------------------------------------- line differences
    S_DC: begin
      dl_we <= 1'b1; dl_wa <= q; dl_wd <= 21'd0;
      q <= q + 8'd1;
      if (q == 8'd223) begin
        q        <= 8'd0;
        init_spr <= 10'd0;
        init_sl  <= 12'd0;
        state    <= S_DB0;
      end
    end
    S_DB0: if (q == n_e) begin
             L       <= 8'd0;
             cur_spr <= init_spr;
             cur_sl  <= init_sl;
             state   <= S_DW0;
           end else state <= S_DB1;
    S_DB1: state <= S_DB2;                       // DRAW[slot] read
    S_DB2: begin
      es <= q_s; eh <= q_h; esl <= q_sl;
      state <= S_DBA;
    end
    S_DBA: if (es < 8'd224) begin
             rmw_a <= es; rmw_sub <= 1'b0; rmw_ret <= S_DBB; state <= S_RMWR;
           end else state <= S_DBB;
    S_DBB: begin
      state <= S_DBN;
      if (esum < 9'd256) begin
        if (esum[7:0] < 8'd224) begin
          rmw_a <= esum[7:0]; rmw_sub <= 1'b1; rmw_ret <= S_DBN; state <= S_RMWR;
        end
      end else if (esum != 9'd256) begin         // wraps: counts from row 0
        init_spr <= init_spr + 10'd1;
        init_sl  <= init_sl + {8'd0, esl};
        rmw_a <= esum[7:0]; rmw_sub <= 1'b1; rmw_ret <= S_DBN; state <= S_RMWR;
      end
    end
    S_DBN: begin q <= q + 8'd1; state <= S_DB0; end

    S_RMWR: state <= S_RMWW;
    S_RMWW: begin
      dl_we <= 1'b1; dl_wa <= rmw_a; dl_wd <= {dsp_out, dsl_out};
      state <= rmw_ret;
    end

    // ---------------------------------------------------------------- the walk
    S_DW0: state <= S_DW1;
    S_DW1: begin
      cur_spr <= cur_spr + {{1{dsp_in[8]}}, dsp_in};
      cur_sl  <= cur_sl + dsl_in;
      state   <= S_DWC;
    end
    S_DWC: if (cur_spr > 10'd32 || cur_sl > 12'd34) begin
             sp <= 8'd0; sv1 <= 1'b0; sv2 <= 1'b0; sv3 <= 1'b0; bvalid <= 1'b0;
             state <= S_SC;
           end else if (L == 8'd223) begin
             i <= 7'd0; state <= S_ST0;
           end else begin
             L <= L + 8'd1; state <= S_DW0;
           end

    // scan the order for the candidate left out least recently
    S_SC: begin
      sv1 <= (sp != n_e);
      if (sp != n_e) sp <= sp + 8'd1;
      sv2    <= sv1;
      sslot2 <= od_q[22:16];
      skey2  <= od_q[15:0];
      sv3    <= sv2;
      sslot3 <= sslot2;
      scand3 <= sc_cand;
      sage3  <= m_shuf ? skey2 : drops - st_q;   // shuffle: the largest random key goes
      sfg3   <= q_fg;
      if (sv3 && scand3 && !((sfg3 != 6'd0) && gp_q) && (!bvalid || sage3 >= bage)) begin   // ties: further back
        bvalid <= 1'b1; best <= sslot3; bage <= sage3; bfg <= sfg3;
      end
      if (sp == n_e && !sv1 && !sv2 && !sv3) state <= S_SCE;
    end
    S_SCE: if (!bvalid) begin
             pinned_over <= 1'b1;            // only pinned actors left: next row
             if (L == 8'd223) begin i <= 7'd0; state <= S_ST0; end
             else begin L <= L + 8'd1; state <= S_DW0; end
           end else if (bfg == 6'd0) state <= S_R1A;
           else begin gq <= 8'd0; state <= S_RG0; end

    // leave out one actor
    S_R1A: state <= S_R1B;
    S_R1B: begin
      rk <= best; es <= q_s; eh <= q_h; esl <= q_sl; rmode <= 1'b0;
      state <= S_RDO;
    end
    // ... or its whole flicker group, in slot order
    S_RG0: if (gq == n_e) state <= S_DWC;
           else state <= S_RG1;
    S_RG1: begin rk <= el_q[24:18]; state <= S_RG2; end
    S_RG2: if (q_kept && q_fg == bfg) begin
             es <= q_s; eh <= q_h; esl <= q_sl; rmode <= 1'b1;
             state <= S_RDO;
           end else begin gq <= gq + 8'd1; state <= S_RG0; end
    S_RDO: begin
      kf_we <= 1'b1; kf_wa <= rk; kf_wd <= 2'b00;   // not kept (locked no longer matters)
      st_we <= 1'b1; st_wa <= rk; st_wd <= drops;
      drops <= drops + 16'd1;
      ndrop <= ndrop + 8'd1;
      if (e_cov) begin
        cur_spr <= cur_spr - 10'd1;
        cur_sl  <= cur_sl - {8'd0, esl};
      end
      state <= S_RA;
    end
    S_RA: if (es < 8'd224 && es > L) begin
            rmw_a <= es; rmw_sub <= 1'b1; rmw_ret <= S_RB; state <= S_RMWR;
          end else state <= S_RB;
    S_RB: begin
      state <= S_RN;
      if (esum < 9'd256) begin
        if (esum[7:0] < 8'd224 && esum[7:0] > L) begin
          rmw_a <= esum[7:0]; rmw_sub <= 1'b0; rmw_ret <= S_RN; state <= S_RMWR;
        end
      end else if (esum != 9'd256 && esum[7:0] > L) begin
        rmw_a <= esum[7:0]; rmw_sub <= 1'b0; rmw_ret <= S_RN; state <= S_RMWR;
      end
    end
    S_RN: if (rmode) begin gq <= gq + 8'd1; state <= S_RG0; end
          else state <= S_DWC;

    // ---------------------------------------------------------------- stamps
    S_ST0: state <= S_ST1;
    S_ST1: begin
      st_act  <= q_act;
      st_back <= drops - st_q;
      state   <= S_ST2;
    end
    S_ST2: begin
      if (!st_act) begin
        st_we <= 1'b1; st_wa <= i; st_wd <= drops;
      end else if (st_back > 16'd32768) begin
        st_we <= 1'b1; st_wa <= i; st_wd <= drops - 16'd32768;
      end
      i <= i + 7'd1;
      if (i == 7'd127) begin
        p <= 8'd0; pos <= 8'd0; hacc <= 8'd0;
        state <= S_OB0;
      end else state <= S_ST0;
    end

    // ------------------------------------------------------------------- OAM
    S_OB0: if (pos[7]) begin
             oam_new  <= oam_wb;
             oam_done <= 1'b1;
             rk_mr    <= 1'b1;
             xp       <= 1'b0;
             xb       <= 10'd0;
             t        <= 3'd0;
             state    <= (COLLIDE != 0) ? S_XC : S_HD;   // no collision: straight to the header
           end else if (ob_lk) state <= S_OBL;  // a locked actor keeps its slot's entry
           else if (p != n_e) state <= S_OB1;
           else begin
             ob_x <= 8'd0; ob_y <= 8'd223; ob_2 <= 8'd0; ob_3 <= 8'd0;
             t <= 3'd0; state <= S_OBW;
           end
    S_OBL: begin ob_slot <= pos[6:0]; ob_lkd <= 1'b1; state <= S_OB2; end
    S_OB1: begin ob_slot <= od_q[22:16]; ob_lkd <= 1'b0; state <= S_OB2; end
    S_OB2: begin                         // the next in order, unless it's locked (placed already)
      if (!ob_lkd) p <= p + 8'd1;
      if (ob_lkd || (q_kept && !q_lkd)) begin
        ob_x <= q_sx[7:0]; ob_y <= q_s - 8'd1; ob_2 <= q_o2; ob_3 <= q_o3;
        hacc <= hacc | ({6'd0, q_lg, q_sx[8]} << {pos[1:0], 1'b0});
        t <= 3'd0; state <= S_OBW;
      end else state <= S_OB0;
    end
    S_OBW: begin
      om_we <= 1'b1;
      case (t)
        3'd0: begin om_wa <= {pos[6:0], 2'd0}; om_wd <= ob_x; end
        3'd1: begin om_wa <= {pos[6:0], 2'd1}; om_wd <= ob_y; end
        3'd2: begin om_wa <= {pos[6:0], 2'd2}; om_wd <= ob_2; end
        3'd3: begin om_wa <= {pos[6:0], 2'd3}; om_wd <= ob_3; end
        default: begin om_wa <= {5'b10000, pos[6:2]}; om_wd <= hacc; hacc <= 8'd0; end
      endcase
      if (t == 3'd4 || (t == 3'd3 && pos[1:0] != 2'd3)) begin
        pos <= pos + 8'd1; state <= S_OB0;
      end else t <= t + 3'd1;
    end

    // ---------------------------------------------------------------- collide
    S_SWGO: begin sw_start <= 1'b1; state <= S_SWW; end
    S_SWW:  if (sw_done) begin t <= 3'd0; state <= S_HD; end
    S_HD: begin
      hd_we <= 1'b1;
      hd_a  <= {8'd0, t};
      case (t)
        3'd0: hd_d <= frame[7:0];
        3'd1: hd_d <= frame[15:8];
        3'd2: hd_d <= sw_listed[7:0];
        3'd3: hd_d <= {7'd0, sw_listed[8]};
        3'd4: hd_d <= {6'd0, pinned_over, sw_ovf};
        3'd5: hd_d <= n_e - ndrop;
        default: hd_d <= 8'd0;
      endcase
      t <= t + 3'd1;
      if (t == 3'd7) state <= S_HDE;
    end
    S_HDE: begin                       // the last header byte has landed
      res_new  <= res_wb;
      res_done <= 1'b1;
      state    <= S_IDLE;
    end
    default: state <= S_IDLE;
  endcase
end

endmodule
