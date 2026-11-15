`timescale 1 ns / 1 ns
// hx_3d_if_tb.v -- directed, self-checking test of hx_3d_if.v (the 3D core's windows).
// Icarus: iverilog -g2012 -I .. -o hx_3d_if_sim hx_3d_if_tb.v ../hx_3d_if.v ../hx_3d_gen.v ../hx_3d_rast.v ../hx_3d_geo.v && vvp -n hx_3d_if_sim
//
// Every byte of every window written with a pattern that differs between windows, then all
// read back (so one window aliasing another, or a wrong offset folding two bytes together,
// fails); the status byte; the page halves apart; the $B2 mirror; and the addresses round the
// windows that must NOT answer.
module hx_3d_if_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  wire        hit;
  wire [7:0]  dout;
  integer     fails = 0, checks = 0, i;

  hx_3d_if dut (.clk(clk), .addr_q(addr), .addr_lo(addr[10:0]), .wr_end(wr_end), .din(din),
                .hit(hit), .dout(dout), .mb_ovr(),
                .b2_req(), .b2_we(), .b2_addr(), .b2_wdata(), .b2_ack(1'b0), .b2_rdata(8'd0));   // the delivery: hx_3d_gen_tb.v, hx_3d_rast_tb.v

  always #5 clk = ~clk;

  task check(input [7:0] got, input [7:0] want, input [23:0] at, input [255:0] what);
    begin
      checks = checks + 1;
      if (got !== want) begin
        fails = fails + 1;
        if (fails < 20) $display("  %0s at %06x: got %02x, want %02x", what, at, got, want);
      end
    end
  endtask

  task write(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk) addr = a; din = d; wr_end = 1;
      @(negedge clk) wr_end = 0;
    end
  endtask

  task read(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk) addr = a;
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  task hits(input [23:0] a, input want);
    begin
      addr = a; #1;
      checks = checks + 1;
      if (hit !== want) begin fails = fails + 1; $display("  hit at %06x: %b, want %b", a, hit, want); end
    end
  endtask

  // the patterns: a byte per window and position, never the same in two windows
  function [7:0] pt(input integer w, input integer k);
    pt = (k * 37 + w * 101 + (k >> 8) * 13) & 255;
  endfunction

  reg [7:0] d;
  initial begin
    // ---- every byte written ----
    for (i = 0; i < 2048; i = i + 1) write(24'h003400 + i, pt(1, i));
    for (i = 1; i < 16; i = i + 1) write(24'h003C20 + i, pt(2, i));
    for (i = 0; i < 16; i = i + 1) write(24'h003CF0 + i, pt(3, i));
    for (i = 0; i < 2048; i = i + 1) write(24'h326000 + i, pt(4, i));
    write(24'h003C20, 8'hFF);                            // FRAME DONE and CLEAR: not a page byte
    for (i = 0; i < 512; i = i + 1) write(24'h326800 + i, 8'h5A);   // the results: read-only

    // ---- and read back ----
    for (i = 0; i < 2048; i = i + 1) begin read(24'h003400 + i, d); check(d, pt(1, i), 24'h003400 + i, "table"); end
    read(24'h003C20, d); check(d, 8'h80, 24'h003C20, "status: a 3D core");
    for (i = 1; i < 16; i = i + 1) begin read(24'h003C20 + i, d); check(d, pt(2, i), 24'h003C20 + i, "page"); end
    for (i = 0; i < 16; i = i + 1) begin read(24'h003CF0 + i, d); check(d, pt(3, i), 24'h003CF0 + i, "page, upper half"); end
    for (i = 0; i < 2048; i = i + 1) begin read(24'h326000 + i, d); check(d, pt(4, i), 24'h326000 + i, "the game's tables"); end
    for (i = 0; i < 512; i = i + 1) begin read(24'h326800 + i, d); check(d, 8'h00, 24'h326800 + i, "results (read-only)"); end
    for (i = 24'h326A00; i < 24'h328000; i = i + 509) begin read(i, d); check(d, 8'h00, i, "past the results"); end
    // the $80-$BF mirror
    read(24'h803455, d); check(d, pt(1, 'h55), 24'h803455, "table at $80");
    read(24'hB26123, d); check(d, pt(4, 'h123), 24'hB26123, "tables at $B2");
    read(24'h803CF5, d); check(d, pt(3, 5), 24'h803CF5, "page at $80");

    // ---- what answers and what doesn't ----
    hits(24'h003400, 1); hits(24'h003BFF, 1); hits(24'h0033FF, 0); hits(24'h003C00, 0);   // the ISR block, the system page
    hits(24'h003C1F, 0); hits(24'h003C20, 1); hits(24'h003C2F, 1); hits(24'h003C30, 0);   // the mover, the multiplier
    hits(24'h003CEF, 0); hits(24'h003CF0, 1); hits(24'h003CFF, 1); hits(24'h003D00, 0);   // the effects page
    hits(24'h325FFF, 0); hits(24'h326000, 1); hits(24'h327FFF, 1); hits(24'h336000, 0);   // the stream port's bank
    hits(24'h313400, 1); hits(24'h403400, 0); hits(24'h723C20, 0); hits(24'h726000, 0);   // any system bank; not A22 = 1
    hits(24'hC03400, 0); hits(24'h3F3CF0, 1);

    $display("hx_3d_if: %0d checks, %0d failed: %0s", checks, fails, fails ? "FAIL" : "PASS");
    $finish;
  end
endmodule
