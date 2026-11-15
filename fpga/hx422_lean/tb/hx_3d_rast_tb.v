`timescale 1 ns / 1 ns
// hx_3d_rast_tb.v -- the 3D core's renderer, steps 3a and 3b, the colour families: hx_3d_rast.v renders
// four scenes of camera-space triangles (R3F2) from the second bus, through the real arbiter (hx_sram2.v)
// into a timed SRAM with the mixer and the mover competing, and each record must be the expected one byte
// for byte (the slot's tail past the record untouched): two of the model's frames, an even then an
// odd one (r3d_ref -fam -tridump's .vtx and .prec), then two random scenes (r3d_vtxgen ... fam: the clip,
// the guard band, slivers, the planes, far snow, random tables; the specification's records).
//   files, in the working folder: s0.vf2 s0.frec (an even frame), s1.vf2 s1.frec (an odd one): from a flight's
//     fNNN.vtx and .prec (docs/3d-core.md has the flight's options) by r3d_geocheck -v2 a.vtx s0.vf2 and
//     r3d_geocheck -pack a.prec s0.frec (the record as the families' player takes it)
//   r0, r1 the same from r3d_vtxgen 1 2000 0 r0 fam; r3d_vtxgen 2 2000 1 r1 fam
//   iverilog -g2012 -I .. -o hx_3d_rast_sim hx_3d_rast_tb.v ../hx_3d_rast.v ../hx_3d_geo.v ../hx_sram2.v sram_model.v
//   vvp -n hx_3d_rast_sim [+cart] [+nomask] [+only=N] [+rand] [+trace]   (from a folder holding hx_3d_masters.hex and hx_3d_geo_uc.hex, hx_3d_geo_rf.hex, hx_3d_geo_rt.hex: the geometry engine loads them; tb\regress.ps1 does all of it)
// The scene at $00000, the ring one slot at $48000; the mover works at $60000 (writing back what's
// there), away from both.
module hx_3d_rast_tb;
  localparam RING = 24'h048000, SLOT = 38400, REC = 34820;
  reg         clk = 0;
  always #5 clk = ~clk;

  reg         on = 0, nomask = 0;
  reg  [15:0] used = 16'd0;
  wire [15:0] written, t_last, t_max;
  wire        b2_req, b2_we, b2_ack;
  wire [18:0] b2_addr;
  wire [7:0]  b2_wdata, b2_rdata;

  hx_3d_rast dut (.clk(clk), .on(on), .base(RING[18:0]), .nring(8'd1), .used(used), .scene_hi(8'd0), .nomask(nomask),
    .written(written), .t_last(t_last), .t_max(t_max),
    .b2_req(b2_req), .b2_we(b2_we), .b2_addr(b2_addr), .b2_wdata(b2_wdata), .b2_ack(b2_ack), .b2_rdata(b2_rdata));

  reg         mx_req = 0, mv_req = 0;
  reg  [18:0] mx_addr = 19'd0, mv_addr = 19'd0;
  reg   [7:0] mv_data = 8'd0;
  wire        mx_ack, mv_ack;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;

  hx_sram2 bus (.clk(clk), .addr_q(24'h000000), .wr_end(1'b0), .din(8'h00),
    .reg_hit(), .dout(),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(1'b0), .mx_wdata(8'd0), .mx_ack(mx_ack), .mx_rdata(),
    .mv_req(mv_req), .mv_addr(mv_addr), .mv_data(mv_data), .mv_ack(mv_ack),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(b2_req), .ae_addr(b2_addr), .ae_ack(b2_ack), .ae_rdata(b2_rdata), .ae_we(b2_we), .ae_wdata(b2_wdata),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  // +cart: near the cart, for the frame time: access length 6 (sram_model.v's shortest; the game sets 5) and the others
  // asking an eighth as often (the default asks hard, to shake the arbiter)
  reg cart = 1'b0;
  reg [15:0] rc = 16'h1234;
  always @(posedge clk) begin
    rc <= rc * 16'd25173 + 16'd13849;
    if (mx_ack) mx_req <= 1'b0;
    else if (~mx_req && rc[9:7] == 3'd3 && (!cart || rc[15:13] == 3'd0)) begin mx_req <= 1'b1; mx_addr <= {rc[14:0], 4'd0}; end
    if (mv_ack) mv_req <= 1'b0;
    else if (~mv_req && rc[12:10] == 3'd5 && (!cart || rc[2:0] == 3'd0)) begin
      mv_req  <= 1'b1;
      mv_addr <= {4'b1100, rc[14:0]};
      mv_data <= mem.mem[{4'b1100, rc[14:0]}];
    end
  end

  integer fails = 0, checks = 0, i, fd, n, only = -1;
  reg [7:0] buf_ [0:299999];
  reg [7:0] want [0:REC - 1];

  task load(input [8*16-1:0] tfile, input [8*16-1:0] prec);
    begin
      fd = $fopen(tfile, "rb");
      if (fd == 0) begin $display("hx_3d_rast: no %0s", tfile); $finish; end
      n = $fread(buf_, fd);
      $fclose(fd);
      if (n > RING) begin $display("hx_3d_rast: %0s is %0d bytes, past the ring at $48000", tfile, n); $finish; end
      for (i = 0; i < n; i = i + 1) mem.mem[i] = buf_[i];
      fd = $fopen(prec, "rb");
      if (fd == 0) begin $display("hx_3d_rast: no %0s", prec); $finish; end
      i = $fread(want, fd);
      $fclose(fd);
      $display("  %0s: %0d bytes, %0d calls that draw + %0d casters", tfile, n, {buf_[5], buf_[4]}, {buf_[7], buf_[6]});
    end
  endtask

  task compare(input [8*8-1:0] what);
    integer bad, first;
    begin
      bad = 0; first = -1;
      for (i = 0; i < REC; i = i + 1) begin
        checks = checks + 1;
        if (mem.mem[RING + i] !== want[i]) begin
          bad = bad + 1;
          if (first < 0) first = i;
          if (bad <= 8) $display("    %0s byte %0d: got %02x, want %02x", what, i, mem.mem[RING + i], want[i]);
        end
      end
      for (i = REC; i < SLOT; i = i + 97) begin
        checks = checks + 1;
        if (mem.mem[RING + i] !== 8'hA5) begin bad = bad + 1; if (bad <= 8) $display("    %0s tail %0d written", what, i); end
      end
      fails = fails + bad;
      $display("  %0s: %0d bytes differ (first %0d); %0d units of 1024 clocks (%0d.%0d ms at 96 MHz)", what, bad, first,
               t_last, t_last * 1024 / 96000, (t_last * 1024 / 9600) % 10);
    end
  endtask

  // frame k: wait for it (one slot: the core waits for the last to be used)
  integer guard;
  task frame(input integer k, input [8*16-1:0] tfile, input [8*16-1:0] prec, input [8*8-1:0] what);
    begin
      load(tfile, prec);
      if (k == 0) begin @(negedge clk) on = 1; end
      else begin @(negedge clk) used = k; end
      guard = 0;
      while (written < k + 1 && guard < 80000) begin repeat (1000) @(posedge clk); guard = guard + 1; end
      if (written < k + 1) begin $display("  %0s: never written", what); fails = fails + 1; end
      else compare(what);
    end
  endtask

  // +trace: where the core is, every 200,000 clocks (a hang shows)
  initial if ($test$plusargs("trace")) forever begin
    repeat (200000) @(posedge clk);
    $display("    . state %0d band %0d call %0d raster %0d drain %0d fetch %0d written %0d", dut.st, dut.j, dut.ti, dut.rs, dut.ds, dut.pst, written);
  end

  initial begin
    for (i = RING; i < RING + SLOT + 64; i = i + 1) mem.mem[i] = 8'hA5;
    if ($test$plusargs("cart")) begin cart = 1'b1; bus.r_len = 4'd6; $display("  +cart: access length 6 (the model's shortest; the cart runs 5), light traffic"); end
    if ($test$plusargs("nomask")) begin nomask = 1'b1; $display("  +nomask: the band bytes ignored"); end
    if ($value$plusargs("only=%d", only)) $display("  +only=%0d: the first %0d frames", only, only);
    if ($test$plusargs("rand")) begin                 // +rand: the random scenes alone (quicker)
      frame(0, "r0.vf2", "r0.frec", "random 0");
      frame(1, "r1.vf2", "r1.frec", "random 1");
    end else begin
      frame(0, "s0.vf2", "s0.frec", "frame 0");
      if (only < 0 || only > 1) frame(1, "s1.vf2", "s1.frec", "frame 1");
      if (only < 0 || only > 2) frame(2, "r0.vf2", "r0.frec", "random 0");
      if (only < 0 || only > 3) frame(3, "r1.vf2", "r1.frec", "random 1");
    end
    $display("hx_3d_rast: %0d checks, %0d failed: %0s", checks, fails, fails ? "FAIL" : "PASS");
    $finish;
  end
endmodule
