`timescale 1 ns / 1 ns
// hx_3d_setup_tb.v -- the front end's per-frame setup (hx_3d_setup.v) against the specification's vectors
// (fpga/hx422_3d/ref/r3d_setupdump.c): each frame's thresholds and slopes, and every tile's level and its
// large tile's far test, asked through the query handshake.
//   copy the vectors to setup.vec in the run's folder, then:
//   iverilog -g2012 -o hx_3d_setup_sim hx_3d_setup_tb.v ../hx_3d_setup.v && vvp -n hx_3d_setup_sim
module hx_3d_setup_tb;
  reg clk = 1'b0;
  always #5 clk = ~clk;

  reg  signed [23:0] alt = 0, ux = 0, uz = 0;
  reg         [15:0] r0 = 0, r1 = 0, r2 = 0, w0 = 0, w1 = 0, w2 = 0;
  reg                start = 1'b0;
  wire               busy, done;
  wire signed [23:0] rt0, rt1, rt2, hi0, hi1, hi2, lo0, lo1, lo2;
  wire        [24:0] rw0, rw1, rw2;
  reg                qreq = 1'b0, qbig = 1'b0;
  reg  signed [15:0] qtx = 0, qtz = 0;
  wire               qvalid;
  wire        [1:0]  qlevel;
  wire               qfar;

  hx_3d_setup dut (.clk(clk), .start(start), .alt_in(alt), .r0_in(r0), .r1_in(r1), .r2_in(r2),
    .w0_in(w0), .w1_in(w1), .w2_in(w2), .ux_in(ux), .uz_in(uz), .busy(busy), .done(done),
    .rt0(rt0), .rt1(rt1), .rt2(rt2), .hi0(hi0), .hi1(hi1), .hi2(hi2), .lo0(lo0), .lo1(lo1), .lo2(lo2),
    .rw0(rw0), .rw1(rw1), .rw2(rw2), .qreq(qreq), .qtx(qtx), .qtz(qtz), .qbig(qbig),
    .qvalid(qvalid), .qlevel(qlevel), .qfar(qfar));

  integer fd, n, fails = 0, checks = 0, frames = 0, tiles = 0, far = 0, guard;
  integer f_alt, f_r0, f_r1, f_r2, f_w0, f_w1, f_w2, f_t, f_ux, f_uz;
  integer e_rt0, e_rt1, e_rt2, e_hi0, e_hi1, e_hi2, e_lo0, e_lo1, e_lo2, e_rw0, e_rw1, e_rw2;
  integer t_tx, t_tz, t_lv, t_far;
  integer lvcount [0:3];
  reg [8*4-1:0] tok;
  reg [7:0] c;
  integer i;

  task check(input integer ok, input [8*48-1:0] what);
    begin
      checks = checks + 1;
      if (ok !== 1'b1) begin
        fails = fails + 1;
        if (fails <= 12) $display("  FAIL: %0s", what);
      end
    end
  endtask

  // one query: big picks the level (0) or the far test (1); waits for qvalid
  task query(input integer x, input integer z, input big);
    begin
      @(negedge clk);
      qtx = x; qtz = z; qbig = big; qreq = 1'b1;
      @(negedge clk);
      qreq = 1'b0;
      guard = 0;
      while (!qvalid && guard < 400) begin @(negedge clk); guard = guard + 1; end
    end
  endtask

  initial begin
    for (i = 0; i < 4; i = i + 1) lvcount[i] = 0;
    fd = $fopen("setup.vec", "r");
    if (fd == 0) begin $display("hx_3d_setup: no setup.vec in this folder"); $finish; end
    n = $fscanf(fd, "%s", tok);
    while (n == 1) begin
      c = tok[7:0];                                  // a one-letter token, right-justified
      if (c == "F") begin
        n = $fscanf(fd, "%d %d %d %d %d %d %d %d %d %d", f_alt, f_r0, f_r1, f_r2, f_w0, f_w1, f_w2, f_t, f_ux, f_uz);
        alt = f_alt; r0 = f_r0; r1 = f_r1; r2 = f_r2; w0 = f_w0; w1 = f_w1; w2 = f_w2; ux = f_ux; uz = f_uz;
        @(negedge clk); start = 1'b1; @(negedge clk); start = 1'b0;
        guard = 0;
        while (!done && guard < 5000) begin @(negedge clk); guard = guard + 1; end
        frames = frames + 1;
      end else if (c == "L") begin
        n = $fscanf(fd, "%d %d %d %d %d %d %d %d %d %d %d %d", e_rt0, e_rt1, e_rt2, e_hi0, e_hi1, e_hi2, e_lo0, e_lo1, e_lo2, e_rw0, e_rw1, e_rw2);
        check(rt0 == e_rt0 && rt1 == e_rt1 && rt2 == e_rt2, "rt8 (the square roots of the outer radii) match");
        check(hi0 == e_hi0 && hi1 == e_hi1 && hi2 == e_hi2, "hi8 (the square roots of the inner radii) match");
        check(lo0 == e_lo0 && lo1 == e_lo1 && lo2 == e_lo2, "lo8 (the square roots of the outer edges) match");
        check(rw0 == e_rw0 && rw1 == e_rw1 && rw2 == e_rw2, "rw (the slopes, 2^24 / (hi8 - lo8)) match");
        if (frames <= 2 && (rt0 != e_rt0 || hi0 != e_hi0 || lo0 != e_lo0 || rw0 != e_rw0))
          $display("  frame %0d: got rt %0d %0d %0d hi %0d %0d %0d lo %0d %0d %0d rw %0d %0d %0d",
            frames, rt0, rt1, rt2, hi0, hi1, hi2, lo0, lo1, lo2, rw0, rw1, rw2);
      end else if (c == "T") begin
        n = $fscanf(fd, "%d %d %d %d", t_tx, t_tz, t_lv, t_far);
        tiles = tiles + 1;
        if (t_far) far = far + 1;
        lvcount[t_lv] = lvcount[t_lv] + 1;
        query(t_tx, t_tz, 0);
        check(qvalid && qlevel == t_lv, "a tile's level");
        query(t_tx, t_tz, 1);
        check(qvalid && qfar == t_far[0], "a large tile's far test");
      end
      n = $fscanf(fd, "%s", tok);
    end
    $fclose(fd);
    $display("  %0d frames, %0d tiles (levels 0..3: %0d %0d %0d %0d; %0d large tiles far)", frames, tiles,
             lvcount[0], lvcount[1], lvcount[2], lvcount[3], far);
    if (fails == 0) $display("hx_3d_setup: %0d checks, 0 failed: PASS", checks);
    else $display("hx_3d_setup: %0d checks, %0d failed: FAIL", checks, fails);
    $finish;
  end
endmodule
