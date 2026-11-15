`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_walk_tb.v -- the tree walk (hx_3d_walk.v) with the setup unit (hx_3d_setup.v) and the second engine
//  (hx_3d_geo.v, its sphere program: the first engine) against the specification's frames (fpga/hx422_3d/ref/r3d_walkdump.c):
//  the window, and every tile's map byte. A vector file may hold several frames; they run one after another
//  in the same walk, so the state carried from one frame to the next is checked too. The tree is read from a
//  hex file (one byte a line); the image's port answers a request in two clocks.
//
//    walkdump <world.r3w> <dir> <frame> walk.vec tree.hex       (one frame; cat them for several)
//    copy hx_3d_geo_uc.hex, hx_3d_geo_rf.hex and hx_3d_geo_rt.hex into the run's folder, then:
//    iverilog -g2012 -o walk_sim hx_3d_walk_tb.v ../hx_3d_walk.v ../hx_3d_setup.v ../hx_3d_geo.v
//    vvp -n walk_sim +vec=walk.vec +tree=tree.hex
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_walk_tb;
  reg clk = 1'b0;
  always #5 clk = ~clk;

  // ---- the setup unit (the frame's levels) ----
  reg  signed [23:0] alt = 0, ux = 0, uz = 0;
  reg         [15:0] r0 = 0, r1 = 0, r2 = 0, w0 = 0, w1 = 0, w2 = 0;
  reg                s_start = 1'b0;
  wire               s_busy, s_done;
  wire signed [23:0] rt0, rt1, rt2, hi0, hi1, hi2, lo0, lo1, lo2;
  wire        [24:0] rw0, rw1, rw2;
  wire               sq_valid, sq_far;
  wire        [1:0]  sq_level;
  wire               wq_req, wq_big;
  wire signed [15:0] wq_tx, wq_tz;

  hx_3d_setup su (.clk(clk), .start(s_start), .alt_in(alt), .r0_in(r0), .r1_in(r1), .r2_in(r2),
    .w0_in(w0), .w1_in(w1), .w2_in(w2), .ux_in(ux), .uz_in(uz), .busy(s_busy), .done(s_done),
    .rt0(rt0), .rt1(rt1), .rt2(rt2), .hi0(hi0), .hi1(hi1), .hi2(hi2), .lo0(lo0), .lo1(lo1), .lo2(lo2),
    .rw0(rw0), .rw1(rw1), .rw2(rw2), .qreq(wq_req), .qtx(wq_tx), .qtz(wq_tz), .qbig(wq_big),
    .qvalid(sq_valid), .qlevel(sq_level), .qfar(sq_far));

  // ---- the second engine (the sphere program) ----
  wire [9:0]  e_entry = 10'd581;      // the sphere's entry (G_ENTRY_SPH in hx_3d_stamp.vh)
  wire        g_start, g_busy;
  wire        x_we;
  wire [8:0]  x_wa;
  wire [47:0] x_wd;
  wire        e_out_we;
  wire [4:0]  e_out_f;
  wire [47:0] e_out_d;
  wire        e_rast_go;

  hx_3d_geo eng (.clk(clk), .start(g_start), .entry(e_entry), .busy(g_busy), .ext_we(x_we), .ext_wa(x_wa),
    .ext_wd(x_wd), .out_we(e_out_we), .out_f(e_out_f), .out_d(e_out_d), .rast_go(e_rast_go), .rast_done(1'b0));

  // ---- the walk ----
  reg  signed [12:0] gx = 0, gz = 0, far = 0, cx = 0, cz = 0;
  reg  signed [15:0] h1 = 0;
  reg         [15:0] loop16 = 0;
  reg                d16 = 1'b0;
  reg                w_start = 1'b0;
  reg                kc_wr = 1'b0;
  reg         [4:0]  kc_idx = 5'd0;
  reg         [47:0] kc_val = 48'd0;
  wire               w_busy, w_done;
  wire signed [9:0]  vx0, vz0;
  wire        [6:0]  gw, gh;
  wire               img_req;
  wire        [23:0] img_addr;
  reg                img_ack = 1'b0;
  reg         [7:0]  img_data = 8'd0;
  reg         [23:0] img_base = 24'd0;
  reg         [23:0] rel0 = 0, rel1 = 0, rel2 = 0, rel3 = 0, rel4 = 0;
  reg         [3:0]  nlog = 4'd7;
  reg         [12:0] m_addr = 13'd0;
  wire        [3:0]  m_rd;

  hx_3d_walk wk (.clk(clk), .start(w_start), .gx(gx), .gz(gz), .far(far), .cx(cx), .cz(cz), .loop16(loop16),
    .d16(d16), .h1(h1), .nlog(nlog), .img_base(img_base), .rel0(rel0), .rel1(rel1), .rel2(rel2), .rel3(rel3),
    .rel4(rel4), .kc_wr(kc_wr), .kc_idx(kc_idx), .kc_val(kc_val), .busy(w_busy), .done(w_done),
    .vx0(vx0), .vz0(vz0), .gw(gw), .gh(gh), .img_req(img_req), .img_addr(img_addr), .img_ack(img_ack),
    .img_data(img_data), .g_start(g_start), .sph_entry(e_entry), .g_busy(g_busy), .x_we(x_we), .x_wa(x_wa),
    .x_wd(x_wd), .o_we(e_out_we), .o_f(e_out_f), .o_d(e_out_d), .q_req(wq_req), .q_tx(wq_tx), .q_tz(wq_tz),
    .q_big(wq_big), .q_valid(sq_valid), .q_far(sq_far), .m_rd_addr(m_addr), .m_rd(m_rd));

  // ---- the image: the tree's bytes; a request is answered two clocks on ----
  reg [7:0] tree [0:87379];
  always @(posedge clk) begin
    img_ack <= 1'b0;
    if (img_req && !img_ack) begin
      img_data <= tree[img_addr];
      img_ack  <= 1'b1;
    end
  end

  // ---- the counts ----
  integer nsph = 0, wcyc = 0, nq = 0, nfar = 0;
  always @(posedge clk) begin
    if (g_start) nsph <= nsph + 1;
    if (w_busy) wcyc <= wcyc + 1;
    if (sq_valid) nq <= nq + 1;
    if (sq_valid && sq_far) nfar <= nfar + 1;
  end

  // ---- the vectors and the frame's run ----
  reg signed [63:0] cc [0:23];
  integer s_alt, s_r0, s_r1, s_r2, s_w0, s_w1, s_w2, s_ux, s_uz;
  integer a_gx, a_gz, a_far, a_cx, a_cz, a_loop, a_d16, a_h1;
  integer n_nt, n_r0, n_r1, n_r2, n_r3, n_r4;
  integer vx, vz, vw, vh;
  integer mv [0:8191];
  integer nm = 0;
  integer fd, n, i, guard, fails = 0, checks = 0, frames = 0;
  integer nsph0, wcyc0, nq0, nfar0;
  reg [8*4-1:0]   tok;
  reg [7:0]       c;
  reg [8*200-1:0] vfile, tfile;
  integer         tx, tz, got;

  task run_frame;
    begin
      frames = frames + 1;
      nsph0 = nsph; wcyc0 = wcyc; nq0 = nq; nfar0 = nfar;

      // the widths the walk assumes (hx_3d_window.v): cells well inside 13 bits, the reach inside 10
      if (a_gx > 3000 || a_gx < -3000 || a_gz > 3000 || a_gz < -3000 || a_cx > 3000 || a_cx < -3000 ||
          a_cz > 3000 || a_cz < -3000 || a_far < 0 || a_far > 1024 || a_loop >= 16384 || vw > 127 || vh > 127) begin
        fails = fails + 1;
        $display("  FAIL: frame %0d: a value outside the walk's widths", frames);
      end

      // the frame's setup (the levels)
      alt = s_alt; r0 = s_r0; r1 = s_r1; r2 = s_r2; w0 = s_w0; w1 = s_w1; w2 = s_w2; ux = s_ux; uz = s_uz;
      @(negedge clk); s_start = 1'b1; @(negedge clk); s_start = 1'b0;
      guard = 0;
      while (!s_done && guard < 5000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 5000) begin $display("hx_3d_walk: the setup unit never finished"); $finish; end
      @(negedge clk);

      // the frame's constants into the engine
      for (i = 0; i < 24; i = i + 1) begin
        @(negedge clk); kc_wr = 1'b1; kc_idx = i; kc_val = cc[i][47:0];
      end
      @(negedge clk); kc_wr = 1'b0;

      // the walk
      gx = a_gx; gz = a_gz; far = a_far; cx = a_cx; cz = a_cz; loop16 = a_loop; d16 = a_d16[0]; h1 = a_h1;
      rel0 = n_r0; rel1 = n_r1; rel2 = n_r2; rel3 = n_r3; rel4 = n_r4;
      img_base = 24'd0; nlog = 4'd7;
      @(negedge clk); w_start = 1'b1; @(negedge clk); w_start = 1'b0;
      guard = 0;
      while (!w_done && guard < 3000000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 3000000) begin $display("hx_3d_walk: the walk never finished"); $finish; end

      // the window
      checks = checks + 1;
      if (vx0 !== vx || vz0 !== vz || gw !== vw || gh !== vh) begin
        fails = fails + 1;
        $display("  FAIL: frame %0d: the window (%0d, %0d) %0d x %0d, the specification (%0d, %0d) %0d x %0d",
                 frames, vx0, vz0, gw, gh, vx, vz, vw, vh);
      end

      // the map, every tile of the window
      for (i = 0; i < vw * vh; i = i + 1) begin
        @(negedge clk); m_addr = i;
        @(posedge clk); #1;
        got = m_rd;
        checks = checks + 1;
        if (got != mv[i]) begin
          fails = fails + 1;
          tx = vx + (i % vw); tz = vz + (i / vw);
          if (fails <= 12) $display("  FAIL: frame %0d: tile (%0d, %0d): the walk %0d, the specification %0d",
                                    frames, tx, tz, got, mv[i]);
        end
      end

      $display("  frame %0d: %0d sphere calls, %0d clocks; %0d tiles in the window; %0d far queries, %0d large tiles drawn whole",
               frames, nsph - nsph0, wcyc - wcyc0, vw * vh, nq - nq0, nfar - nfar0);
    end
  endtask

  initial begin
    if (!$value$plusargs("vec=%s", vfile)) vfile = "walk.vec";
    if (!$value$plusargs("tree=%s", tfile)) tfile = "tree.hex";
    $readmemh(tfile, tree);
    fd = $fopen(vfile, "r");
    if (fd == 0) begin $display("hx_3d_walk: no %0s in this folder", vfile); $finish; end

    // each frame's vectors, in order: C, S, W, N, O, then its map bytes (the run follows the last one)
    n = $fscanf(fd, "%s", tok);
    while (n == 1) begin
      c = tok[7:0];
      if (c == "C") begin
        for (i = 0; i < 24; i = i + 1) n = $fscanf(fd, "%d", cc[i]);
      end else if (c == "S") begin
        n = $fscanf(fd, "%d %d %d %d %d %d %d %d %d", s_alt, s_r0, s_r1, s_r2, s_w0, s_w1, s_w2, s_ux, s_uz);
      end else if (c == "W") begin
        n = $fscanf(fd, "%d %d %d %d %d %d %d %d", a_gx, a_gz, a_far, a_cx, a_cz, a_loop, a_d16, a_h1);
      end else if (c == "N") begin
        n = $fscanf(fd, "%d %d %d %d %d %d", n_nt, n_r0, n_r1, n_r2, n_r3, n_r4);
      end else if (c == "O") begin
        n = $fscanf(fd, "%d %d %d %d", vx, vz, vw, vh);
        nm = 0;
      end else if (c == "M") begin
        n = $fscanf(fd, "%d", mv[nm]);
        nm = nm + 1;
        if (nm == vw * vh) begin run_frame; nm = 0; end
      end
      n = $fscanf(fd, "%s", tok);
    end
    $fclose(fd);

    if (frames == 0) begin $display("hx_3d_walk: no frames in %0s", vfile); $finish; end
    if (fails == 0) $display("hx_3d_walk: %0d frames, %0d checks, 0 failed: PASS", frames, checks);
    else $display("hx_3d_walk: %0d frames, %0d checks, %0d failed: FAIL", frames, checks, fails);
    $finish;
  end
endmodule
