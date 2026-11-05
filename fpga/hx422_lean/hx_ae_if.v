`timescale 1 ns / 1 ns
// ============================================================
//  hx_ae_if.v -- the actor engine (T14, fpga/cores/actor/hx_actor.v) on the
//  SNES bus: the table window, the registers, and the OAM and results
//  windows. Design: docs/actor-engine.md.
//
//  All in the system banks (A22 = 0: $00-$3F, $80-$BF), fast (3.58 MHz)
//  and outside PSRAM:
//
//    $3400-$3BFF  R/W  the actor table, 128 slots x 16 bytes. Write it any
//                      time except between GO and TAKEN (the engine copies
//                      it then, 10.7 us); reads in that span return garbage.
//    $32:6000-621F  R  the OAM image (544 bytes: 512 low table, 32 high),
//                      as at the last OAM latch. GP-DMA it to $2104 in
//                      vblank. Also at $B2. $6220-$67FF mirror junk.
//    $32:6800-6E87  R  the results (1,672 bytes, ref/actor_ref.h), as at
//                      the last results latch. Also at $B2.
//
//    $3C20  W  command, any bits at once:
//                bit 0 GO      run a frame (ignored while busy)
//                bit 1 CLEAR   idle only: stamps 0, frame 0, leave-out
//                              counter = $3C28-29 (wins over GO)
//                bit 2 LATCH OAM      the OAM window shows the newest
//                                     complete image (the NMI, before its DMA)
//                bit 3 LATCH RESULTS  likewise the results window
//           R  status: bit 0 busy, bit 1 TAKEN (the table may be written),
//                bit 2 OAM READY, bit 3 RESULTS READY (both for the last
//                GO: cleared when one is taken, set when that half is done),
//                bit 6 the shuffle and direct sorts are built in, bit 7 the
//                collider is (rev 0.52: build options, both off by default.
//                Without the collider the results are the header alone, no
//                contacts; without the modes, options bits 4-3 are ignored)
//    $3C21  R/W  options: bit 0 count on-screen slivers only, bit 1 collide
//                on 2x2-pixel cells, bit 2 no collision (rev 0.39: every
//                collide byte read as 0, so GO only draws; the results
//                still come, with no contacts), bits 4-3 the sort mode (rev
//                0.47: 0 depth, 1 shuffle, 2-3 direct)
//    $3C22  R/W  OBSEL: the value the game wrote to $2101
//    $3C24-25  R/W  camera x (signed, low first)
//    $3C26-27  R/W  camera y
//    $3C28-29  R/W  the leave-out counter CLEAR loads
//    $3C2A-2B  R    frames run since CLEAR
//    Camera, OBSEL and options are taken at GO: the next frame's may be
//    written straight after it.
//
//  The second bus: one more client of hx_sram2, below the copier.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_ae_if #(
  parameter COLLIDE = 1,
  parameter MODES   = 1
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,       // decode timing
  input      [16:0] addr_lo,      // SNES_ADDR[16:0]: block-RAM addressing
  input             wr_end,
  input       [7:0] din,
  output            hit,
  output reg  [7:0] dout,

  // ---- the second bus (hx_sram2): hold req until ack; ack is one clock ----
  output            b2_req,
  output     [18:0] b2_addr,
  input             b2_ack,
  input       [7:0] b2_rdata
);

  // ---- decode ----------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  wire tbl_hit = sysbank & ((addr_q[15:10] == 6'b001101) | (addr_q[15:10] == 6'b001110));
  wire reg_hit = sysbank & (addr_q[15:4] == 12'h3C2);
  wire win     = sysbank & (addr_q[21:16] == 6'h32) & (addr_q[15:12] == 4'h6);
  wire oam_hit = win & ~addr_q[11];
  wire res_hit = win &  addr_q[11];
  assign hit = tbl_hit | reg_hit | oam_hit | res_hit;

  // $3400-$37FF and $3800-$3BFF: table byte {A11, A9-A0}
  wire [10:0] tbl_wa = {addr_q[11], addr_q[9:0]};
  wire [10:0] tbl_ra = {addr_lo[11], addr_lo[9:0]};

  // ---- registers ---------------------------------------------------------------
  reg  [7:0] r_opts = 8'd0, r_obsel = 8'd0;
  reg [15:0] r_cx = 16'd0, r_cy = 16'd0, r_drops = 16'd0;
  reg        go = 1'b0, clear = 1'b0, oam_latch = 1'b0, res_latch = 1'b0;
  reg        oam_rdy = 1'b0, res_rdy = 1'b0;
  wire       busy, taken, oam_done, res_done;
  wire [15:0] frame;
  wire  [7:0] tbl_rdata, oam_rdata, res_rdata;

  // power-on reset for the engine: 15 clocks
  reg  [3:0] rcnt = 4'd0;
  wire       rst = ~&rcnt;
  always @(posedge clk) if (rst) rcnt <= rcnt + 4'd1;

  wire reg_wr = wr_end & reg_hit;
  wire cmd_wr = reg_wr & (addr_q[3:0] == 4'h0);

  always @(posedge clk) begin
    go        <= cmd_wr & din[0];
    clear     <= cmd_wr & din[1];
    oam_latch <= cmd_wr & din[2];
    res_latch <= cmd_wr & din[3];
    if (reg_wr) begin
      case (addr_q[3:0])
        4'h1: r_opts       <= din;
        4'h2: r_obsel      <= din;
        4'h4: r_cx[7:0]    <= din;
        4'h5: r_cx[15:8]   <= din;
        4'h6: r_cy[7:0]    <= din;
        4'h7: r_cy[15:8]   <= din;
        4'h8: r_drops[7:0] <= din;
        4'h9: r_drops[15:8] <= din;
        default: ;
      endcase
    end
    // the ready flags belong to the last GO the engine took
    if (go & ~clear & ~busy & ~rst) begin
      oam_rdy <= 1'b0;
      res_rdy <= 1'b0;
    end else begin
      if (oam_done) oam_rdy <= 1'b1;
      if (res_done) res_rdy <= 1'b1;
    end
  end

  hx_actor #(.COLLIDE(COLLIDE), .MODES(MODES)) eng (
    .clk(clk), .rst(rst),
    .tbl_we(wr_end & tbl_hit), .tbl_addr(tbl_wa), .tbl_data(din),
    .tbl_raddr(tbl_ra), .tbl_rdata(tbl_rdata),
    .cam_x(r_cx), .cam_y(r_cy), .obsel(r_obsel), .opts(r_opts),
    .go(go), .clear(clear), .clear_drops(r_drops),
    .busy(busy), .taken(taken), .oam_done(oam_done), .res_done(res_done), .frame(frame),
    .oam_latch(oam_latch), .oam_raddr(addr_lo[9:0]), .oam_rdata(oam_rdata),
    .res_latch(res_latch), .res_raddr(addr_lo[10:0]), .res_rdata(res_rdata),
    .b2_req(b2_req), .b2_addr(b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata)
  );

  // ---- read data -----------------------------------------------------------
  always @* begin
    if (reg_hit) begin
      case (addr_q[3:0])
        4'h0: dout = {COLLIDE != 0, MODES != 0, 2'd0, res_rdy, oam_rdy, taken, busy};
        4'h1: dout = r_opts;
        4'h2: dout = r_obsel;
        4'h4: dout = r_cx[7:0];
        4'h5: dout = r_cx[15:8];
        4'h6: dout = r_cy[7:0];
        4'h7: dout = r_cy[15:8];
        4'h8: dout = r_drops[7:0];
        4'h9: dout = r_drops[15:8];
        4'hA: dout = frame[7:0];
        4'hB: dout = frame[15:8];
        default: dout = 8'h00;
      endcase
    end else if (tbl_hit) dout = tbl_rdata;
    else if (oam_hit)     dout = oam_rdata;
    else                  dout = res_rdata;
  end

endmodule
