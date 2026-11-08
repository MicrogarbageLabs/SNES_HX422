`timescale 1 ns / 1 ns
// hx_3d_rast_tb.v -- the 3D core's back end, step 3a: hx_3d_rast.v renders two of the model's frames
// (an even one, then an odd one) from scenes on the second bus, through the real arbiter (hx_sram2.v)
// into a timed SRAM with the mixer and the mover competing, and each record must be the model's
// (r3d_ref -tridump's .prec) byte for byte; the slot's tail past the record untouched.
//   files, in the working folder: s0.tri s0.prec (an even frame), s1.tri s1.prec (an odd one), e.g.
//     r3d_ref -tridump -nosky -sun -forestpath -sprites -clouds fly d 40; copy d/f010.* and d/f011.*
//   iverilog -g2012 -o hx_3d_rast_sim hx_3d_rast_tb.v ../hx_3d_rast.v ../hx_sram2.v sram_model.v
//   vvp -n hx_3d_rast_sim
// The scene at $00000, the ring one slot at $48000; the mover works at $60000 (writing back what's
// there), away from both.
module hx_3d_rast_tb;
  localparam RING = 24'h048000, SLOT = 38400, REC = 34816;
  reg         clk = 0;
  always #5 clk = ~clk;

  reg         on = 0;
  reg  [15:0] used = 16'd0;
  wire [15:0] written, t_last, t_max;
  wire        b2_req, b2_we, b2_ack;
  wire [18:0] b2_addr;
  wire [7:0]  b2_wdata, b2_rdata;

  hx_3d_rast dut (.clk(clk), .on(on), .base(RING[18:0]), .nring(8'd1), .used(used), .scene_hi(8'd0),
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

  integer fails = 0, checks = 0, i, fd, n;
  reg [7:0] buf_ [0:299999];
  reg [7:0] want [0:REC - 1];

  task load(input [8*16-1:0] tfile, input [8*16-1:0] prec);
    begin
      fd = $fopen(tfile, "rb");
      if (fd == 0) begin $display("hx_3d_rast: no %0s", tfile); $finish; end
      n = $fread(buf_, fd);
      $fclose(fd);
      for (i = 0; i < n; i = i + 1) mem.mem[i] = buf_[i];
      fd = $fopen(prec, "rb");
      if (fd == 0) begin $display("hx_3d_rast: no %0s", prec); $finish; end
      i = $fread(want, fd);
      $fclose(fd);
      $display("  %0s: %0d bytes, %0d triangles + %0d casters", tfile, n, {buf_[5], buf_[4]}, {buf_[7], buf_[6]});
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

  integer guard;
  initial begin
    for (i = RING; i < RING + SLOT + 64; i = i + 1) mem.mem[i] = 8'hA5;
    if ($test$plusargs("cart")) begin cart = 1'b1; bus.r_len = 4'd6; $display("  +cart: access length 6 (the model's shortest; the cart runs 5), light traffic"); end
    load("s0.tri", "s0.prec");
    @(negedge clk) on = 1;
    guard = 0;
    while (written < 16'd1 && guard < 40000) begin repeat (1000) @(posedge clk); guard = guard + 1; end
    compare("frame 0");
    load("s1.tri", "s1.prec");               // the core waits: one slot, none used yet
    @(negedge clk) used = 16'd1;
    guard = 0;
    while (written < 16'd2 && guard < 40000) begin repeat (1000) @(posedge clk); guard = guard + 1; end
    compare("frame 1");
    $display("hx_3d_rast: %0d checks, %0d failed: %0s", checks, fails, fails ? "FAIL" : "PASS");
    $finish;
  end
endmodule
