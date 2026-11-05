`timescale 1ns / 1ps
// ============================================================
//  hx_actor_tb.v -- co-sim of hx_actor against actor_ref.c
//
//  +case=N picks vec/caseNN_* (+dir=vcost for the cost scenes). The bench
//  fills the 512 KB second bus with random bytes, lays the case's image
//  over it, clears the engine's state to the case's starting counter, then
//  for every frame: writes the table through the 65816 port, sets the
//  registers, GO, waits for both halves, latches, and compares every OAM
//  byte and the results (header, touched, the listed contacts) with the
//  golden. The bus model has random latency and checks the port contract:
//  b2_req and b2_addr held until b2_ack. It also checks `taken` comes
//  before the OAM, and that GO while busy is ignored. From `taken` to the
//  end of the run it writes random bytes into the table every clock, as a
//  65816 editing the next frame would.
//
//  Prints the worst load time (GO to taken), draw time (GO to OAM done)
//  and total, and the bus reads, per case.
//
//  Built with -DLEAN, the engine is the lean one (COLLIDE 0, MODES 0) and
//  the vectors are vlean/: the same scenes, run by the model with collision
//  off and the depth sort.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_actor_tb;

reg clk = 1'b0;
always #5 clk = ~clk;

reg         rst = 1'b1;
reg         tbl_we = 1'b0;
reg  [10:0] tbl_addr = 11'd0;
reg  [7:0]  tbl_data = 8'd0;
reg  [15:0] cam_x = 16'd0, cam_y = 16'd0;
reg  [7:0]  obsel = 8'd0, opts = 8'd0;
reg         go = 1'b0, clear = 1'b0;
reg  [15:0] clear_drops = 16'd0;
wire        busy, taken, oam_done, res_done;
wire [15:0] frame;
reg         oam_latch = 1'b0, res_latch = 1'b0;
reg  [9:0]  oam_raddr = 10'd0;
wire [7:0]  oam_rdata;
reg  [10:0] res_raddr = 11'd0;
wire [7:0]  res_rdata;
wire        b2_req;
wire [18:0] b2_addr;
reg         b2_ack = 1'b0;
reg  [7:0]  b2_rdata = 8'd0;

`ifdef LEAN
hx_actor #(.COLLIDE(0), .MODES(0)) dut (
`else
hx_actor dut (
`endif
  .clk(clk), .rst(rst),
  .tbl_we(tbl_we), .tbl_addr(tbl_addr), .tbl_data(tbl_data),
  .tbl_raddr(11'd0), .tbl_rdata(),
  .cam_x(cam_x), .cam_y(cam_y), .obsel(obsel), .opts(opts),
  .go(go), .clear(clear), .clear_drops(clear_drops),
  .busy(busy), .taken(taken), .oam_done(oam_done), .res_done(res_done), .frame(frame),
  .oam_latch(oam_latch), .oam_raddr(oam_raddr), .oam_rdata(oam_rdata),
  .res_latch(res_latch), .res_raddr(res_raddr), .res_rdata(res_rdata),
  .b2_req(b2_req), .b2_addr(b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata)
);


// ---- +prof: clocks per phase of each run, from the engine's state -----------
// RMW clocks count toward the phase that issued them.
integer pc [0:17];
integer pk, plast = 0, prof = 0;
initial if ($test$plusargs("prof")) prof = 1;
function integer pcat(input [5:0] s, input rkm);
  if (s == 6'd48)                    pcat = 1;   // copy
  else if (s >= 6'd2 && s <= 6'd9)   pcat = 2;   // load
  else if ((s >= 6'd10 && s <= 6'd13) || s == 6'd49) pcat = rkm ? 10 : 3;   // sort: draw, colliders
  else if (s >= 6'd14 && s <= 6'd20) pcat = 4;   // line counts
  else if (s >= 6'd23 && s <= 6'd25) pcat = 5;   // line walk
  else if (s == 6'd26 || s == 6'd27) pcat = 6;   // candidate scan
  else if (s >= 6'd28 && s <= 6'd36) pcat = 7;   // leave-outs
  else if (s == 6'd37 || s == 6'd38 || s == 6'd47) pcat = 8;   // stamps
  else if (s >= 6'd39 && s <= 6'd42) pcat = 9;   // OAM build
  else if (s == 6'd43 || s == 6'd44) pcat = 11;  // sweep
  else if (s == 6'd45 || s == 6'd46) pcat = 12;  // header
  else                               pcat = 0;
endfunction
`ifndef LEAN
always @(posedge clk) if (prof) begin
  if (go && !busy) for (pk = 0; pk < 18; pk = pk + 1) pc[pk] = 0;
  if (busy) begin
    pk = (dut.state == 6'd21 || dut.state == 6'd22) ? plast : pcat(dut.state, dut.rk_m);
    plast = pk;
    pc[pk] = pc[pk] + 1;
    if (pk == 11) begin
      if (dut.g_col.u_sweep.cst == 3'd1)                              pc[13] = pc[13] + 1;   // clearing
      else if (dut.g_col.u_sweep.f_busy && dut.g_col.u_sweep.p_busy) pc[14] = pc[14] + 1;   // both
      else if (dut.g_col.u_sweep.f_busy)                             pc[15] = pc[15] + 1;   // fetch only
      else if (dut.g_col.u_sweep.p_busy)                             pc[16] = pc[16] + 1;   // pairs only
      else                                                           pc[17] = pc[17] + 1;
    end
  end
end
`endif
task show_prof(input integer cs, input integer f);
  if (prof)
    $display("prof case %0d frame %0d: copy %0d load %0d rank %0d counts %0d walk %0d scan %0d leaveout %0d stamps %0d oam %0d | crank %0d sweep %0d (clear %0d both %0d fetch %0d pairs %0d other %0d) header %0d",
             cs, f, pc[1], pc[2], pc[3], pc[4], pc[5], pc[6], pc[7], pc[8], pc[9],
             pc[10], pc[11], pc[13], pc[14], pc[15], pc[16], pc[17], pc[12]);
endtask

reg  [7:0]  mem [0:524287];
reg  [7:0]  fb  [0:4271];                // regs 8, table 2048, OAM 544, results 1672
reg  [15:0] info [0:1];

localparam T0 = 8, O0 = 8 + 2048, R0 = 8 + 2048 + 544;

integer errors = 0;
integer reads  = 0;

// ---- second-bus model -----------------------------------------------------------
reg         waiting = 1'b0;
reg  [18:0] req_addr;
integer     lat;

always @(posedge clk) begin
  b2_ack <= 1'b0;
  if (!waiting) begin
    if (b2_req && !b2_ack) begin
      waiting  <= 1'b1;
      req_addr <= b2_addr;
      lat      <= 2 + ($urandom % 7);
    end
  end else begin
    if (!b2_req || b2_addr != req_addr) begin
      if (errors < 20)
        $display("FAIL: b2_req/b2_addr not held until b2_ack (%05x -> %05x, req=%0d)",
                 req_addr, b2_addr, b2_req);
      errors = errors + 1;
    end
    if (lat <= 1) begin
      b2_ack   <= 1'b1;
      b2_rdata <= mem[req_addr];
      waiting  <= 1'b0;
      reads     = reads + 1;
    end else
      lat <= lat - 1;
  end
end

// ---- run ------------------------------------------------------------------------------
integer cs, nf, f, k, cyc, dcyc, tcyc, dmax, tmax, kmax, bad, ncon, nres, taken_seen, mo, mr, skip, mid_bad;
reg  [7:0]  shown_oam [0:543];           // what the SNES side should be reading
reg  [7:0]  shown_res [0:135];
string  dir, fn;

task fail_byte(input [8*8-1:0] what, input integer idx, input [7:0] got, input [7:0] want);
  begin
    if (bad < 6)
      $display("FAIL case %0d frame %0d: %0s byte %0d got %02x want %02x", cs, f, what, idx, got, want);
    bad = bad + 1;
  end
endtask

initial begin
  if (!$value$plusargs("case=%d", cs)) cs = 0;
  if (!$value$plusargs("dir=%s", dir)) dir = "vec";
  for (k = 0; k < 524288; k = k + 1) mem[k] = $urandom;
  fn = $sformatf("%0s/case%02d_mem.hex", dir, cs);
  $readmemh(fn, mem);
  fn = $sformatf("%0s/case%02d_info.hex", dir, cs);
  $readmemh(fn, info);
  nf = info[0];

  repeat (4) @(posedge clk);
  rst <= 1'b0;
  @(posedge clk);
  clear_drops <= info[1];
  clear <= 1'b1;
  @(posedge clk);
  clear <= 1'b0;
  @(posedge clk);
  while (busy) @(posedge clk);

  dmax = 0; tmax = 0; kmax = 0;
  for (k = 0; k < 544; k = k + 1) shown_oam[k] = 8'd0;
  for (k = 0; k < 136; k = k + 1) shown_res[k] = 8'd0;
  mo = 0; mr = 0;
  for (f = 0; f < nf; f = f + 1) begin
    fn = $sformatf("%0s/case%02d_f%03d.hex", dir, cs, f);
    $readmemh(fn, fb);
    for (k = 0; k < 2048; k = k + 1) begin
      tbl_we <= 1'b1; tbl_addr <= k; tbl_data <= fb[T0 + k];
      @(posedge clk);
    end
    tbl_we <= 1'b0;
    cam_x <= {fb[1], fb[0]};
    cam_y <= {fb[3], fb[2]};
    obsel <= fb[4];
    opts  <= fb[5];
    go <= 1'b1;
    @(posedge clk);
    go <= 1'b0;
    cam_x <= ~cam_x; cam_y <= ~cam_y; obsel <= ~obsel; opts <= ~opts;   // latched at GO
    cyc = 0; dcyc = -1; tcyc = -1; taken_seen = 0; mid_bad = 0;
    // Skip the post-run latch now and then (a missed vblank): the next run
    // then overwrites the newest image, and the SNES side must fall back to
    // the one it shows. Through every run, latch early and keep reading:
    // the SNES side must see exactly what it was shown, never a torn image.
    skip = (nf > 2) && (f % 4 == 2) && (f != nf - 1);
    while (tcyc < 0 && cyc < 4000000) begin
      oam_raddr <= mo; res_raddr <= mr;
      @(posedge clk);
      #1;
      cyc = cyc + 1;
      if (cyc >= 2 && (oam_rdata !== shown_oam[mo] || res_rdata !== shown_res[mr])) begin
        if (mid_bad == 0)
          $display("FAIL case %0d frame %0d: read during the run, cycle %0d: OAM %0d = %02x want %02x, results %0d = %02x want %02x",
                   cs, f, cyc, mo, oam_rdata, shown_oam[mo], mr, res_rdata, shown_res[mr]);
        mid_bad = mid_bad + 1;
      end
      mo = (mo + 1) % 544;
      mr = (mr + 1) % 136;
      if (cyc == 3) go <= 1'b1;                          // GO while busy: ignored
      if (cyc == 4) go <= 1'b0;
      if (cyc == 10) begin oam_latch <= 1'b1; res_latch <= 1'b1; end
      if (cyc == 11) begin oam_latch <= 1'b0; res_latch <= 1'b0; end
      if (taken && !taken_seen) begin taken_seen = 1; if (cyc > kmax) kmax = cyc; end
      // after taken the 65816 may edit the table: scribble on it every clock
      // (the next frame rewrites all of it), so a read of the live table fails
      if (taken_seen) begin tbl_we <= 1'b1; tbl_addr <= $urandom; tbl_data <= $urandom; end
      if (oam_done) begin
        dcyc = cyc;
        if (!taken_seen) begin $display("FAIL case %0d frame %0d: OAM before taken", cs, f); errors = errors + 1; end
      end
      if (res_done) tcyc = cyc;
    end
    tbl_we <= 1'b0;
    if (tcyc < 0) begin
      $display("FAIL case %0d frame %0d: timeout (busy=%0d)", cs, f, busy);
      $finish;
    end
    if (dcyc > dmax) dmax = dcyc;
    if (tcyc > tmax) tmax = tcyc;
    show_prof(cs, f);
    @(posedge clk);
    if (busy) begin $display("FAIL case %0d frame %0d: the GO while busy started a run", cs, f); errors = errors + 1; end
    errors = errors + mid_bad;
    if (skip) continue;

    oam_latch <= 1'b1; res_latch <= 1'b1;
    @(posedge clk);
    oam_latch <= 1'b0; res_latch <= 1'b0;
    bad = 0;
    for (k = 0; k < 544; k = k + 1) begin
      oam_raddr <= k;
      @(posedge clk);
      #1;
      if (oam_rdata !== fb[O0 + k]) fail_byte("OAM", k, oam_rdata, fb[O0 + k]);
      shown_oam[k] = fb[O0 + k];
    end
    for (k = 0; k < 136; k = k + 1) shown_res[k] = fb[R0 + k];
    ncon = fb[R0 + 2] + 256 * fb[R0 + 3];
    nres = 136 + 6 * ncon;
    for (k = 0; k < nres; k = k + 1) begin
      res_raddr <= k;
      @(posedge clk);
      #1;
      if (res_rdata !== fb[R0 + k]) fail_byte("results", k, res_rdata, fb[R0 + k]);
    end
    if (frame !== {fb[R0 + 1], fb[R0]}) begin
      $display("FAIL case %0d frame %0d: frame register %0d", cs, f, frame); bad = bad + 1;
    end
    errors = errors + bad;
    if (errors > 0) f = nf;                              // stop at the first bad frame
  end

  $display("case %0d: %0d frames, taken <= %0d clk, draw <= %0d clk, total <= %0d clk, %0d bus reads %s",
           cs, nf, kmax, dmax, tmax, reads, (errors == 0) ? "OK" : "FAIL");
  $finish;
end

endmodule
