`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_if.v -- the 3D core's windows on the SNES bus (docs/3d-core.md,
//  "The 65816 interface"), in place of the actor engine (build-fpga -Core3D,
//  HX_CORE3D). Step 1 of the 3D core: the windows and their block RAM; the
//  world engine and the renderer read them through a second port later.
//
//  All in the system banks (A22 = 0: $00-$3F, $80-$BF), fast and outside PSRAM:
//
//    $3400-$3BFF     R/W  the live mesh sprite table, 64 slots x 32 B
//    $3C20           W    bit 0 FRAME DONE, bit 1 CLEAR (every slot's flags 0, the results 0)
//                    R    bit 0 TAKEN, bit 1 LATE, bit 2 RESULTS READY (all 0 until the
//                         renderer runs), bit 7 1: a 3D core
//    $3C21-$3C2F     R/W  the register page (features, time of day, camera...)
//    $3CF0-$3CFF     R/W  its upper half: the spec's $3C30-$3C39 (yaw, pitch, the pad, its
//                         slot, the star rate, the moon), moved: $3C30-$3C3B is the
//                         multiplier, which the 3D core keeps (an open item in the spec;
//                         the PC emulator does the same)
//    $32:6000-$67FF  R/W  presets, lights, fog zones, shapes, animations, animation state
//    $32:6800-$69FF  R    the results (0 until the engine writes them); $69F0-$69F3 for now the back
//                         end's last and longest frame (step 3a), 1024 clocks a unit
//    $32:6A00-$7FFF  R    0
//  Also at $B2.
//
//  Reads come from block RAM read every clock at the live address (as hx_sys's ISR
//  block), so the byte is ready long before the SNES samples it.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_if (
  input             clk,
  input      [23:0] addr_q,       // decode timing
  input      [10:0] addr_lo,      // SNES_ADDR[10:0]: block-RAM addressing
  input             wr_end,
  input       [7:0] din,
  output            hit,
  output reg  [7:0] dout,
  output            mb_ovr,       // step 2: the core answers the player's mailbox (main.v: not the command block)

  // the second bus (hx_sram2's actor port): the scene read, the frame records written
  output            b2_req,
  output            b2_we,
  output     [18:0] b2_addr,
  output      [7:0] b2_wdata,
  input             b2_ack,
  input       [7:0] b2_rdata
);

  wire sysbank = ~addr_q[22];
  wire [15:0] a = addr_q[15:0];
  wire tbl_hit = sysbank & (a >= 16'h3400) & (a < 16'h3C00);
  wire pg_hit  = sysbank & (a[15:4] == 12'h3C2);
  wire pg2_hit = sysbank & (a[15:4] == 12'h3CF);
  wire fr_go_w = wr_end & pg_hit & (a[3:0] == 4'h0) & din[3];   // $3C20 bit 3 written: the front end's frame (a trial)
  wire fr_busy, fr_done, fr_ok;
  wire b32     = sysbank & (addr_q[21:16] == 6'h32) & (a[15:13] == 3'b011);
  wire in_hit  = b32 & (a[12:11] == 2'b00);               // $6000-$67FF
  wire res_hit = b32 & (a[12:9] == 4'b0100);              // $6800-$69FF

  // ---- step 2: the delivery. $3CFA bit 0 on, bit 1 the test pattern, bit 2 (step 3a) the scene
  // (step 3b: an R3V1 scene, camera-space triangles), bit 3 its band bytes ignored (a test);
  // $3CFB-$3CFD the ring's base on the second bus, $3CFE its slots, $3CFF the scene's address in
  // 2 KB units. While on, the core fills the ring (hx_3d_gen.v: the pattern; hx_3d_rast.v: the
  // scene rendered) and is the other end of the player's mailbox at $2BC0 (the ARM's for a file,
  // hx_fmv.c): it reads the count the player writes at $2BC0-$2BC1 (taken at the high byte), and
  // answers $2BCC-$2BCD (the frames written), $2BCE (0) and $2BCF (1: running) itself ----
  reg        d_on = 1'b0, d_pat = 1'b0, d_scene = 1'b0, d_nomask = 1'b0;   // (bit 3, step 3b: the scene's band bytes ignored)
  reg [18:0] d_base = 19'd0;
  reg  [7:0] d_nring = 8'd0, d_scene_hi = 8'd0;
  reg  [7:0] used_lo = 8'd0;
  reg [15:0] used = 16'd0;
  wire [15:0] g_written, r_written, t_last, t_max;
  wire on_pat = d_on & d_pat, on_scene = d_on & d_scene & ~d_pat;
  wire [15:0] written = on_scene ? r_written : g_written;
  wire mb_rng = sysbank & (a[15:2] == 14'h0AF3);         // $2BCC-$2BCF
  assign mb_ovr = d_on & mb_rng;
  always @(posedge clk) begin
    if (wr_end & pg2_hit) begin
      case (a[3:0])
        4'hA: begin d_on <= din[0]; d_pat <= din[1]; d_scene <= din[2]; d_nomask <= din[3]; end
        4'hB: d_base[7:0]   <= din;
        4'hC: d_base[15:8]  <= din;
        4'hD: d_base[18:16] <= din[2:0];
        4'hE: d_nring <= din;
        4'hF: d_scene_hi <= din;
        default: ;
      endcase
    end
    if (wr_end & sysbank & (a == 16'h2BC0)) used_lo <= din;
    if (wr_end & sysbank & (a == 16'h2BC1)) used <= {din, used_lo};
  end

  wire        g_req, r_req, r_we;
  wire [18:0] g_addr, r_addr;
  wire  [7:0] g_wdata, r_wdata;
`ifdef HX_3D_PATTERN                                      // (build-fpga -Pattern3D: step 2's test pattern, which the C4 bring-up ROM asks for)
  hx_3d_gen gen (
    .clk(clk), .on(on_pat), .base(d_base), .nring(d_nring), .used(used), .written(g_written),
    .b2_req(g_req), .b2_addr(g_addr), .b2_wdata(g_wdata), .b2_ack(b2_ack & on_pat)
  );
`else                                                     // (not in the core as built, John 2026-11-13: $3CFA bit 1 then delivers nothing)
  assign g_req = 1'b0;
  assign g_addr = 19'd0;
  assign g_wdata = 8'd0;
  assign g_written = 16'd0;
`endif
  hx_3d_rast rast (
    .clk(clk), .on(on_scene), .base(d_base), .nring(d_nring), .used(used), .scene_hi(d_scene_hi), .nomask(d_nomask),
    .written(r_written), .t_last(t_last), .t_max(t_max),
    .b2_req(r_req), .b2_we(r_we), .b2_addr(r_addr), .b2_wdata(r_wdata), .b2_ack(b2_ack), .b2_rdata(b2_rdata),
    .fr_go(fr_go_w), .fr_busy(fr_busy), .fr_done(fr_done), .fr_ok(fr_ok)
  );
  // (one is on at a time; off, each drops its request at once)
  assign b2_req   = (on_scene | fr_busy) ? r_req : g_req;
  assign b2_we    = (on_scene | fr_busy) ? r_we : 1'b1;
  assign b2_addr  = (on_scene | fr_busy) ? r_addr : g_addr;
  assign b2_wdata = (on_scene | fr_busy) ? r_wdata : g_wdata;

  assign hit = tbl_hit | pg_hit | pg2_hit | b32 | mb_ovr;

  wire wr = wr_end & hit;

  // ---- the sprite table: offset = address - $3400 (mod 2 KB: + $400) ----
  reg [7:0] tbl [0:2047];
  reg [7:0] tbl_q;
  wire [10:0] tbl_a = addr_lo + 11'h400;
  always @(posedge clk) begin
    if (wr & tbl_hit) tbl[tbl_a] <= din;
    tbl_q <= tbl[tbl_a];
  end

  // ---- the game's tables at $32:6000-$67FF ----
  reg [7:0] inp [0:2047];
  reg [7:0] inp_q;
  always @(posedge clk) begin
    if (wr & in_hit) inp[addr_lo] <= din;
    inp_q <= inp[addr_lo];
  end

  // ---- the results at $32:6800-$69FF (the engine's port comes with it) ----
  reg [7:0] res [0:511];
  reg [7:0] res_q;
  integer i;
  initial for (i = 0; i < 512; i = i + 1) res[i] = 8'd0;
  always @(posedge clk) res_q <= res[addr_lo[8:0]];

  // ---- the register page: $3C20-$3C2F at 0-15, $3CF0-$3CFF at 16-31 ----
  reg [7:0] pg [0:31];
  reg [7:0] pg_q;
  wire [4:0] pg_a = {addr_lo[7], addr_lo[3:0]};        // $3C2x: bit 7 0; $3CFx: bit 7 1
  always @(posedge clk) begin
    if (wr & (pg_hit | pg2_hit) & ~(pg_hit & (a[3:0] == 4'h0))) pg[pg_a] <= din;
    pg_q <= pg[pg_a];
  end

  // ---- $3C20: the command and the status ----
  reg done_pend = 1'b0;                                   // FRAME DONE since the last snapshot (the renderer's)
  always @(posedge clk)
    if (wr & pg_hit & (a[3:0] == 4'h0) & din[0]) done_pend <= 1'b1;
  // the front end's frame (the trial): bit 3 done (since the last start), bit 4 the map's checksum matched
  reg fr_done_r = 1'b0, fr_ok_r = 1'b0;
  always @(posedge clk) begin
    if (fr_go_w) fr_done_r <= 1'b0;
    else if (fr_done) begin fr_done_r <= 1'b1; fr_ok_r <= fr_ok; end
  end
  wire [7:0] status = {1'b1, 2'b00, fr_ok_r, fr_done_r, 3'b000};                              // a 3D core; TAKEN, LATE, RESULTS READY come with the renderer

  always @* begin
    if (mb_ovr)                           dout = a[1] ? {7'd0, a[0]} : (a[0] ? written[15:8] : written[7:0]);
    else if (tbl_hit)                     dout = tbl_q;
    else if (pg_hit & (a[3:0] == 4'h0))   dout = status;
    else if (pg_hit | pg2_hit)            dout = pg_q;
    else if (in_hit)                      dout = inp_q;
    else if (res_hit & (a[8:2] == 7'h7C)) // $32:69F0-69F3: the back end's frame times (step 3a), 1024 clocks a unit
      case (a[1:0])
        2'd0: dout = t_last[7:0]; 2'd1: dout = t_last[15:8];
        2'd2: dout = t_max[7:0];  default: dout = t_max[15:8];
      endcase
    else if (res_hit)                     dout = res_q;
    else                                  dout = 8'h00;
  end

endmodule
