`timescale 1 ns / 1 ns
// hx_win_tb.v — directed, self-checking test of hx_win.v (rev 0.51).
// Icarus: iverilog -g2012 -o hx_win_sim hx_win_tb.v ../hx_win.v && vvp -n hx_win_sim
//
// The mapping is main.v's, copied here so the bench checks the address that
// reaches PSRAM rather than the module's outputs alone.
module hx_win_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg  [7:0]  din = 8'h00;
  wire        hit, in_window;
  wire [7:0]  dout;
  wire [2:0]  top;
  integer     fails = 0, checks = 0, i, b;

  hx_win dut (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din), .reg_hit(hit),
              .dout(dout), .in_window(in_window), .top(top));

  wire [23:0] mapped = {in_window ? top : {1'b0, ~addr[23] & addr[22], addr[21]}, addr[20:0]};

  always #5 clk = ~clk;

  task check(input [23:0] got, input [23:0] want, input [255:0] what);
    begin
      checks = checks + 1;
      if (got !== want) begin
        fails = fails + 1;
        $display("  %0s: got %06x, want %06x", what, got, want);
      end
    end
  endtask

  task write(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk) addr = a; din = d; wr_end = 1;
      @(negedge clk) wr_end = 0;
    end
  endtask

  // every SNES bank's address in the window, at the given offset
  task map_all(input [2:0] t);
    begin
      for (b = 8'hE0; b <= 8'hFF; b = b + 1) begin
        addr = {b[7:0], 16'h1234}; #1;
        check(mapped, {t, b[4:0] , 16'h1234}, "window");
      end
      addr = 24'hE00000; #1; check(mapped, {t, 21'h000000}, "window, first byte");
      addr = 24'hFFFFFF; #1; check(mapped, {t, 21'h1FFFFF}, "window, last byte");
      // nothing else moves, whatever's selected
      addr = 24'hC00000; #1; check(mapped, 24'h000000, "ROM");
      addr = 24'hC8ABCD; #1; check(mapped, 24'h08ABCD, "cart RAM");
      addr = 24'hDFFFFF; #1; check(mapped, 24'h1FFFFF, "under the window");
      addr = 24'h401234; #1; check(mapped, 24'h401234, "slow");
      addr = 24'h7DFFFF; #1; check(mapped, 24'h7DFFFF, "slow, last");
      addr = 24'h208000; #1; check(mapped, 24'h208000, "mirror");
      addr = 24'hA0FFFF; #1; check(mapped, 24'h20FFFF, "mirror");
      addr = 24'h00FFFC; #1; check(mapped, 24'h00FFFC, "vectors");
    end
  endtask

  initial begin
    #2;
    check({21'd0, top}, 24'd1, "default");
    map_all(3'b001);

    // the four hidden windows, then back
    for (i = 4; i <= 7; i = i + 1) begin
      write(24'h003CD0, i[7:0]);
      check({21'd0, top}, i, "select");
      addr = 24'h003CD0; #1;
      check({16'd0, dout}, i, "read back");
      check({23'd0, hit}, 24'd1, "hit");
      map_all(i[2:0]);
    end
    write(24'h003CD0, 8'd1);
    map_all(3'b001);

    // what's refused lands on the default
    write(24'h003CD0, 8'd6);
    write(24'h003CD0, 8'd0);
    check({21'd0, top}, 24'd1, "0 refused");
    write(24'h003CD0, 8'd6);
    write(24'h003CD0, 8'd2);
    check({21'd0, top}, 24'd1, "2 refused");
    write(24'h003CD0, 8'd6);
    write(24'h003CD0, 8'd3);
    check({21'd0, top}, 24'd1, "3 refused");
    // high bits don't count
    write(24'h003CD0, 8'hFD);
    check({21'd0, top}, 24'd5, "high bits ignored");

    // only this register, in the banks with A22 = 0
    write(24'h003CD0, 8'd4);
    write(24'h003CD1, 8'd7);
    check({21'd0, top}, 24'd4, "next address");
    write(24'h403CD0, 8'd7);
    check({21'd0, top}, 24'd4, "A22 set");
    write(24'h803CD0, 8'd6);
    check({21'd0, top}, 24'd6, "another bank with A22 = 0");

    // a read doesn't write
    @(negedge clk) addr = 24'h003CD0; din = 8'd7;
    repeat (4) @(negedge clk);
    check({21'd0, top}, 24'd6, "a read");

    if (fails == 0) $display("PASS hx_win: %0d checks", checks);
    else $display("FAIL hx_win: %0d of %0d checks", fails, checks);
    $finish;
  end
endmodule
