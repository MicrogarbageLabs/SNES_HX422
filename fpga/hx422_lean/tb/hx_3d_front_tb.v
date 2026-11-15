`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_front_tb.v -- one frame of the front end (hx_3d_front.v): the ROM's frame (front_rom.hex, from a flight's
//  frame 0 by gen_front_rom.py) through the setup unit and the walk on the geometry engine (hx_3d_geo.v, the
//  first engine with the sphere program), the tree read from a model of the SRAM. The map's checksum must be
//  the ROM's (ok), and the frame must finish (done).
//    copy front_rom.hex, tree.hex (walkdump's), hx_3d_geo_uc.hex, hx_3d_geo_rf.hex, hx_3d_geo_rt.hex into the
//    run's folder, then:
//    iverilog -g2012 -o front_sim hx_3d_front_tb.v ../hx_3d_front.v ../hx_3d_walk.v ../hx_3d_window.v
//      ../hx_3d_setup.v ../hx_3d_geo.v
//    vvp -n front_sim
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_front_tb;
  reg clk = 1'b0;
  always #5 clk = ~clk;

  reg        go = 1'b0;
  wire       busy, done, ok;
  wire       e_start, e_busy, e_we, e_out_we;
  wire [9:0] e_entry;
  wire [8:0] e_wa;
  wire [47:0] e_wd, e_out_d;
  wire [4:0] e_out_f;
  wire       b2_req;
  wire [18:0] b2_addr;
  reg        b2_ack = 1'b0;
  reg  [7:0] b2_rdata = 8'd0;
  wire       rast_go;

  hx_3d_front fr (
    .clk(clk), .go(go), .busy(busy), .done(done), .ok(ok),
    .e_start(e_start), .e_entry(e_entry), .e_busy(e_busy), .e_we(e_we), .e_wa(e_wa), .e_wd(e_wd),
    .e_out_we(e_out_we), .e_out_f(e_out_f), .e_out_d(e_out_d),
    .b2_req(b2_req), .b2_addr(b2_addr), .b2_ack(b2_ack), .b2_rdata(b2_rdata));

  hx_3d_geo eng (.clk(clk), .start(e_start), .entry(e_entry), .busy(e_busy), .ext_we(e_we), .ext_wa(e_wa),
    .ext_wd(e_wd), .out_we(e_out_we), .out_f(e_out_f), .out_d(e_out_d), .rast_go(rast_go), .rast_done(1'b0));

  // the SRAM's tree: a read answered two clocks on
  reg [7:0] tree [0:87379];
  always @(posedge clk) begin
    b2_ack <= 1'b0;
    if (b2_req && !b2_ack) begin
      b2_rdata <= tree[b2_addr];
      b2_ack   <= 1'b1;
    end
  end

  integer cyc = 0, guard;
  always @(posedge clk) if (busy) cyc <= cyc + 1;

  initial begin
    $readmemh("tree.hex", tree);
    repeat (4) @(negedge clk);
    @(negedge clk); go = 1'b1;
    @(negedge clk); go = 1'b0;
    guard = 0;
    while (!done && guard < 3000000) begin @(negedge clk); guard = guard + 1; end
    if (guard >= 3000000) begin
      $display("hx_3d_front: the frame never finished");
    end else begin
      $display("  the frame: %0d clocks; the map checksum %04x, the ROM's %04x", cyc, fr.ck, fr.ck_exp);
      if (ok) $display("hx_3d_front: the map matches the specification: PASS");
      else    $display("hx_3d_front: the map checksum differs: FAIL");
    end
    $finish;
  end
endmodule
