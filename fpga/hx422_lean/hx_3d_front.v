`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_front.v -- one frame of the front end: the setup unit (hx_3d_setup.v) and the tree walk (hx_3d_walk.v,
//  with hx_3d_window.v) run on the geometry engine and the second bus, and the map is checked.
//
//  The frame's values come from front_rom.hex (gen_front_rom.py: a flight's frame 0 from the specification's
//  vectors, the tree's place in the SRAM, the expected map checksum). A run, after go (idle only):
//    1. the scalars are fetched from the ROM into the setup's and the walk's input registers (~44 clocks);
//    2. the frame's 24 constants stream from the ROM into the engine's register file (the walk's kc writes);
//    3. the setup runs the frame's levels; the walk runs the frame (its far queries go to the setup);
//    4. the map is read back and folded into a checksum (rotl 1, xor each byte), which is compared with the
//       ROM's. ok then says whether it matched; done pulses at the end.
//  The front owns the engine and the second bus while busy (the caller muxes them in); its tree reads are
//  the walk's, at the tree's place (img_base: the SRAM address, 19 bits).
//
//  The layout the ROM follows is in gen_front_rom.py. The sphere's entry in the engine's program is G_SPH
//  (hx_3d_stamp.vh's G_ENTRY_SPH); the tree's levels are the packer's (REL0..REL4).
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_front (
  input             clk,
  input             go,                 // a pulse: run the frame (idle only)
  output            busy,
  output reg        done = 1'b0,        // a pulse at the end of the frame
  output reg        ok = 1'b0,          // the map's checksum matched the ROM's (set at each run's end)
  // the geometry engine (hx_3d_geo.v), while busy
  output            e_start,
  output      [9:0] e_entry,
  input             e_busy,
  output            e_we,
  output      [8:0] e_wa,
  output     [47:0] e_wd,
  input             e_out_we,
  input       [4:0] e_out_f,
  input      [47:0] e_out_d,
  // the second bus, reads, while busy
  output            b2_req,
  output     [18:0] b2_addr,
  input             b2_ack,
  input       [7:0] b2_rdata
);

  localparam [9:0]  G_SPH = 10'd581;                   // the sphere's entry (hx_3d_stamp.vh: G_ENTRY_SPH)
  localparam [23:0] REL0 = 24'd0, REL1 = 24'd65536, REL2 = 24'd81920, REL3 = 24'd86016, REL4 = 24'd87040;

  // ---- the ROM ----
  reg [7:0] rom [0:255];
  initial $readmemh("front_rom.hex", rom);

  // ---- the sequencer ----
  localparam S_IDLE = 4'd0, S_LD = 4'd1, S_LDE = 4'd2, S_KC = 4'd3, S_KCE = 4'd4, S_SU = 4'd5, S_SUW = 4'd6,
             S_WALK = 4'd7, S_WW = 4'd8, S_CK = 4'd9, S_CMP = 4'd10, S_DONE = 4'd11;
  reg [3:0] st = S_IDLE;
  assign busy = (st != S_IDLE);

  // ---- the scalars: fetched in order (0..43, then 188, 189), each byte written a clock after its fetch ----
  reg  [7:0] ra = 8'd0;
  reg  [7:0] rq = 8'd0, rqi = 8'd0;
  reg        rqv = 1'b0;
  always @(posedge clk) begin
    rq  <= rom[ra];
    rqi <= ra;
    rqv <= (st == S_LD);
  end
  always @(posedge clk) begin
    if (st == S_IDLE && go) ra <= 8'd0;
    else if (st == S_LD) begin
      ra <= (ra == 8'd43) ? 8'd188 : ra + 8'd1;
    end
  end

  reg [23:0] alt_r = 24'd0, ux_r = 24'd0, uz_r = 24'd0, ib_r = 24'd0;
  reg [15:0] r0_r = 16'd0, r1_r = 16'd0, r2_r = 16'd0, w0_r = 16'd0, w1_r = 16'd0, w2_r = 16'd0;
  reg [12:0] gx_r = 13'd0, gz_r = 13'd0, far_r = 13'd0, cx_r = 13'd0, cz_r = 13'd0;
  reg [15:0] loop_r = 16'd0, h1_r = 16'd0, ck_exp = 16'd0;
  reg        d16_r = 1'b0;
  always @(posedge clk) if (rqv) case (rqi)
    8'd0:  alt_r[7:0]   <= rq;   8'd1:  alt_r[15:8]  <= rq;   8'd2:  alt_r[23:16] <= rq;
    8'd3:  r0_r[7:0]    <= rq;   8'd4:  r0_r[15:8]   <= rq;
    8'd5:  r1_r[7:0]    <= rq;   8'd6:  r1_r[15:8]   <= rq;
    8'd7:  r2_r[7:0]    <= rq;   8'd8:  r2_r[15:8]   <= rq;
    8'd9:  w0_r[7:0]    <= rq;   8'd10: w0_r[15:8]   <= rq;
    8'd11: w1_r[7:0]    <= rq;   8'd12: w1_r[15:8]   <= rq;
    8'd13: w2_r[7:0]    <= rq;   8'd14: w2_r[15:8]   <= rq;
    8'd15: ux_r[7:0]    <= rq;   8'd16: ux_r[15:8]   <= rq;   8'd17: ux_r[23:16] <= rq;
    8'd18: uz_r[7:0]    <= rq;   8'd19: uz_r[15:8]   <= rq;   8'd20: uz_r[23:16] <= rq;
    8'd21: gx_r[7:0]    <= rq;   8'd22: gx_r[12:8]   <= rq[4:0];
    8'd23: gz_r[7:0]    <= rq;   8'd24: gz_r[12:8]   <= rq[4:0];
    8'd25: far_r[7:0]   <= rq;   8'd26: far_r[12:8]  <= rq[4:0];
    8'd27: cx_r[7:0]    <= rq;   8'd28: cx_r[12:8]   <= rq[4:0];
    8'd29: cz_r[7:0]    <= rq;   8'd30: cz_r[12:8]   <= rq[4:0];
    8'd31: loop_r[7:0]  <= rq;   8'd32: loop_r[15:8] <= rq;
    8'd33: d16_r        <= rq[0];
    8'd34: h1_r[7:0]    <= rq;   8'd35: h1_r[15:8]   <= rq;
    8'd36: ib_r[7:0]    <= rq;   8'd37: ib_r[15:8]   <= rq;   8'd38: ib_r[18:16] <= rq[2:0];
    8'd188: ck_exp[7:0] <= rq;   8'd189: ck_exp[15:8] <= rq;
    default: ;
  endcase

  // ---- the frame's constants: 144 bytes from the ROM at 44, six a constant, into the walk's kc writes ----
  reg  [7:0] kaddr = 8'd0;
  reg  [7:0] kq = 8'd0;
  reg        kqv = 1'b0;
  reg  [2:0] kj = 3'd0;
  reg  [4:0] kc_c = 5'd0;
  reg [47:0] kc_val = 48'd0;
  reg        kc_wr = 1'b0;
  reg  [4:0] kc_idx = 5'd0;
  always @(posedge clk) begin
    kq  <= rom[8'd44 + kaddr];
    kqv <= (st == S_KC);
  end
  always @(posedge clk) begin
    if (st == S_IDLE) begin kaddr <= 8'd0; kc_c <= 5'd0; kj <= 3'd0; end
    else if (st == S_KC) kaddr <= kaddr + 8'd1;
    kc_wr <= 1'b0;
    if (kqv) begin
      kc_val <= {kq, kc_val[47:8]};
      if (kj == 3'd5) begin
        kj <= 3'd0; kc_wr <= 1'b1; kc_idx <= kc_c; kc_c <= kc_c + 5'd1;
      end else kj <= kj + 3'd1;
    end
  end

  // ---- the setup unit and the walk ----
  reg  su_start = 1'b0, w_start = 1'b0;
  wire su_busy, su_done, su_qv, su_qf;
  wire [1:0] su_ql;
  wire signed [23:0] s_rt0, s_rt1, s_rt2, s_hi0, s_hi1, s_hi2, s_lo0, s_lo1, s_lo2;
  wire        [24:0] s_rw0, s_rw1, s_rw2;
  wire        w_qreq, w_qbig;
  wire signed [15:0] w_qtx, w_qtz;
  hx_3d_setup su (
    .clk(clk), .start(su_start), .alt_in(alt_r), .r0_in(r0_r), .r1_in(r1_r), .r2_in(r2_r),
    .w0_in(w0_r), .w1_in(w1_r), .w2_in(w2_r), .ux_in(ux_r), .uz_in(uz_r), .busy(su_busy), .done(su_done),
    .rt0(s_rt0), .rt1(s_rt1), .rt2(s_rt2), .hi0(s_hi0), .hi1(s_hi1), .hi2(s_hi2), .lo0(s_lo0), .lo1(s_lo1), .lo2(s_lo2),
    .rw0(s_rw0), .rw1(s_rw1), .rw2(s_rw2), .qreq(w_qreq), .qtx(w_qtx), .qtz(w_qtz), .qbig(w_qbig),
    .qvalid(su_qv), .qlevel(su_ql), .qfar(su_qf));

  wire        w_done, w_busy;
  wire signed [9:0] w_vx0, w_vz0;
  wire        [6:0] w_gw, w_gh;
  wire        w_img_req, w_g_start, w_x_we;
  wire [23:0] w_img_addr;
  wire  [8:0] w_x_wa;
  wire [47:0] w_x_wd;
  wire  [3:0] w_m_rd;
  reg  [12:0] m_addr = 13'd0;
  hx_3d_walk wk (
    .clk(clk), .start(w_start), .gx(gx_r), .gz(gz_r), .far(far_r), .cx(cx_r), .cz(cz_r), .loop16(loop_r),
    .d16(d16_r), .h1(h1_r), .nlog(4'd7), .img_base({5'd0, ib_r[18:0]}), .rel0(REL0), .rel1(REL1), .rel2(REL2),
    .rel3(REL3), .rel4(REL4), .kc_wr(kc_wr), .kc_idx(kc_idx), .kc_val(kc_val), .busy(w_busy), .done(w_done),
    .vx0(w_vx0), .vz0(w_vz0), .gw(w_gw), .gh(w_gh), .img_req(w_img_req), .img_addr(w_img_addr), .img_ack(b2_ack),
    .img_data(b2_rdata), .g_start(w_g_start), .sph_entry(G_SPH), .g_busy(e_busy), .x_we(w_x_we), .x_wa(w_x_wa),
    .x_wd(w_x_wd), .o_we(e_out_we), .o_f(e_out_f), .o_d(e_out_d), .q_req(w_qreq), .q_tx(w_qtx), .q_tz(w_qtz),
    .q_big(w_qbig), .q_valid(su_qv), .q_far(su_qf), .m_rd_addr(m_addr), .m_rd(w_m_rd));

  assign e_start = w_g_start;
  assign e_entry = G_SPH;
  assign e_we    = w_x_we;
  assign e_wa    = w_x_wa;
  assign e_wd    = w_x_wd;
  assign b2_req  = w_img_req;
  assign b2_addr = w_img_addr[18:0];

  // ---- the checksum of the map, read back in order ----
  reg [12:0] ncell = 13'd0, ci = 13'd0;
  reg [15:0] ck = 16'd0;
  reg        vd1 = 1'b0, vd2 = 1'b0;
  always @(posedge clk) begin
    vd1 <= 1'b0;
    if (st == S_CK) begin
      if (ci < ncell) begin m_addr <= ci; ci <= ci + 13'd1; vd1 <= 1'b1; end
    end
    vd2 <= vd1;
    if (vd2) ck <= {ck[14:0], ck[15]} ^ {12'd0, w_m_rd};
    if (st == S_WW) begin ck <= 16'd0; ci <= 13'd0; end
  end

  // ---- the states ----
  always @(posedge clk) begin
    done <= 1'b0;
    su_start <= 1'b0;
    w_start <= 1'b0;
    case (st)
      S_IDLE: if (go) st <= S_LD;
      S_LD: begin
        if (ra == 8'd189) st <= S_LDE;
      end
      S_LDE: st <= S_KC;
      S_KC: if (kaddr == 8'd143) st <= S_KCE;
      S_KCE: st <= S_SU;
      S_SU: begin su_start <= 1'b1; st <= S_SUW; end
      S_SUW: if (su_done) st <= S_WALK;
      S_WALK: begin w_start <= 1'b1; st <= S_WW; end
      S_WW: if (w_done) begin
        ncell <= w_gw * w_gh;
        st <= S_CK;
      end
      S_CK: if (ci == ncell && !vd1 && !vd2) st <= S_CMP;
      S_CMP: begin ok <= (ck == ck_exp); st <= S_DONE; end
      S_DONE: begin done <= 1'b1; st <= S_IDLE; end
      default: st <= S_IDLE;
    endcase
  end

endmodule
