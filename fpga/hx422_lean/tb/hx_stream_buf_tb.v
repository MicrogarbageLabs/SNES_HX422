`timescale 1 ns / 1 ns
// ============================================================
//  hx_stream_buf_tb.v -- the stream lanes (T9 rework, step 2).
//
//  Checks the properties the rest of the design will lean on, not just
//  that a byte written comes back:
//
//    - a sample is little-endian: the ARM writes int16 LE and the mixer
//      must see the same number, or every stream is noise
//    - the address auto-increments, because THAT is the write pointer:
//      wr_pos is a by-product of writing and the filler compares against
//      it directly, so if the increment is wrong the filler reads data
//      that was never written
//    - wr_pos counts the lane the sample landed in, and only that lane
//    - wr_pos moves on the sample, not on the byte: a half-written sample
//      must not be visible, or the filler can read a low byte paired with
//      a stale high byte
//    - lanes do not alias, which separate patterns catch and one cannot.
//      All four are checked: lane 3 exists because three lanes cost the
//      same eight M9K as four, and an unexercised lane is an unbuilt one
//    - a burst crossing the end of the buffer wraps to zero
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stream_buf_tb;

  reg clk = 1'b0;
  always #5 clk = ~clk;                             // 100 MHz, near the 96 of the core

  reg         rst = 1'b1;
  reg         set_addr = 1'b0;
  reg  [12:0] addr = 13'd0;
  reg         wr = 1'b0;
  reg  [7:0]  wdata = 8'd0;
  reg  [1:0]  f_lane = 2'd0;
  reg  [9:0]  f_off = 10'd0;
  wire [15:0] f_data;
  wire [23:0] wr_pos0, wr_pos1, wr_pos2, wr_pos3;

  integer errors = 0;

  hx_stream_buf dut (
    .clk(clk), .rst(rst),
    .mcu_set_addr(set_addr), .mcu_addr(addr), .mcu_wr(wr), .mcu_data(wdata),
    .f_lane(f_lane), .f_off(f_off), .f_data(f_data),
    .wr_pos0(wr_pos0), .wr_pos1(wr_pos1), .wr_pos2(wr_pos2), .wr_pos3(wr_pos3)
  );

  task check(input [255:0] name, input integer got, input integer want);
    begin
      if (got !== want) begin
        $display("FAIL %0s: got %0d want %0d", name, got, want);
        errors = errors + 1;
      end else
        $display("  ok  %0s = %0d", name, got);
    end
  endtask

  task seta(input [12:0] a);
    begin
      @(posedge clk); set_addr <= 1'b1; addr <= a;
      @(posedge clk); set_addr <= 1'b0;
    end
  endtask

  task wbyte(input [7:0] d);
    begin
      @(posedge clk); wr <= 1'b1; wdata <= d;
      @(posedge clk); wr <= 1'b0;
      //  One more edge before returning. The DUT samples wr on the second
      //  edge and updates wr_pos there with a nonblocking assignment, so a
      //  check that runs the instant the task returns reads the value from
      //  BEFORE the write -- which showed up as wr_pos lagging by exactly
      //  one sample. Settling here also strengthens the half-written-sample
      //  check: it now proves the low byte does not move wr_pos even after
      //  the write has fully landed, rather than merely not yet.
      @(posedge clk);
    end
  endtask

  //  A sample as the ARM writes it: low byte then high byte.
  task wsample(input [15:0 ] v);
    begin
      wbyte(v[7:0]);
      wbyte(v[15:8]);
    end
  endtask

  task rsample(input [1:0] ln, input [9:0] off);
    begin
      @(posedge clk); f_lane <= ln; f_off <= off;
      @(posedge clk);                                // address registered
      @(posedge clk);                                // f_q valid
    end
  endtask

  integer k;
  reg [23:0] p0, p1, p2, p3;

  initial begin
    repeat (4) @(posedge clk);
    rst <= 1'b0;
    @(posedge clk);

    // ---- 1. a sample round-trips, little-endian ----------------------
    //  Deliberately asymmetric so a byte swap is a different number and
    //  not the same one read differently.
    seta(13'd0);
    wsample(16'h1234);
    rsample(2'd0, 10'd0);
    check("a sample reads back little-endian", f_data, 16'h1234);

    // ---- 2. the address auto-increments, which IS the write pointer ---
    wsample(16'hABCD);                               // should land at sample 1
    rsample(2'd0, 10'd1);
    check("the next sample lands at the next offset", f_data, 16'hABCD);
    rsample(2'd0, 10'd0);
    check("and did not overwrite the first", f_data, 16'h1234);
    check("wr_pos0 counted two samples", wr_pos0, 2);

    // ---- 3. wr_pos moves on the sample, not the byte ------------------
    //  A half-written sample must not be visible. If wr_pos advanced on
    //  the low byte, the filler could pair it with a stale high byte --
    //  a click on every seam, and one that would be blamed on the seam.
    p0 = wr_pos0;
    wbyte(8'h99);                                    // low byte only
    check("a half-written sample does not move wr_pos", wr_pos0, p0);
    wbyte(8'h88);                                    // now complete it
    check("completing it does", wr_pos0, p0 + 1);
    rsample(2'd0, 10'd2);
    check("and the completed sample is correct", f_data, 16'h8899);

    // ---- 4. the lanes do not alias -----------------------------------
    //  Two different patterns, because one pattern cannot tell "lane 1
    //  read lane 0" from "both lanes hold the same thing".
    seta(13'd2048);                                  // lane 1, sample 0
    wsample(16'h5A5A);
    seta(13'd4096);                                  // lane 2, sample 0
    wsample(16'hC3C3);
    seta(13'd6144);                                  // lane 3, sample 0
    wsample(16'h0FF0);

    rsample(2'd1, 10'd0);
    check("lane 1 holds its own sample", f_data, 16'h5A5A);
    rsample(2'd2, 10'd0);
    check("lane 2 holds its own sample", f_data, 16'hC3C3);
    rsample(2'd3, 10'd0);
    check("lane 3 holds its own sample", f_data, 16'h0FF0);
    rsample(2'd0, 10'd0);
    check("lane 0 is untouched by any of them", f_data, 16'h1234);

    check("wr_pos1 counted only lane 1", wr_pos1, 1);
    check("wr_pos2 counted only lane 2", wr_pos2, 1);
    check("wr_pos3 counted only lane 3", wr_pos3, 1);
    check("wr_pos0 unchanged by the other lanes", wr_pos0, 3);

    // ---- 5. a burst fills consecutive offsets ------------------------
    //  The case the DMA actually produces: one address, then nothing but
    //  data. 300 samples is more than a lane's 1,024 bytes of low/high
    //  pairs would be if the increment were per sample instead of byte.
    seta(13'd0);
    for (k = 0; k < 300; k = k + 1) wsample(k[15:0] + 16'd1);
    check("a 300-sample burst moved wr_pos0 by 300", wr_pos0 - 3, 300);

    rsample(2'd0, 10'd0);
    check("burst sample 0", f_data, 1);
    rsample(2'd0, 10'd150);
    check("burst sample 150", f_data, 151);
    rsample(2'd0, 10'd299);
    check("burst sample 299", f_data, 300);

    // ---- 6. the address wraps at the end of the buffer ---------------
    //  8,192 bytes across four lanes. Writing the last sample then one
    //  more must come back to zero rather than running off the array.
    seta(13'd8190);                                  // the last sample
    wsample(16'h7777);
    rsample(2'd3, 10'd1023);
    check("the last sample in lane 3", f_data, 16'h7777);

    wsample(16'h6666);                               // wrapped to byte 0
    rsample(2'd0, 10'd0);
    check("the write after the end wrapped to lane 0 sample 0", f_data, 16'h6666);

    // ---- 7. set_addr does not disturb the data -----------------------
    p0 = wr_pos0; p1 = wr_pos1; p2 = wr_pos2; p3 = wr_pos3;
    seta(13'd2048);
    seta(13'd4096);
    seta(13'd6144);
    seta(13'd0);
    check("set_addr alone does not move wr_pos0", wr_pos0, p0);
    check("set_addr alone does not move wr_pos1", wr_pos1, p1);
    check("set_addr alone does not move wr_pos2", wr_pos2, p2);
    check("set_addr alone does not move wr_pos3", wr_pos3, p3);

    if (errors == 0) $display("STREAM BUF TB PASS");
    else             $display("STREAM BUF TB FAIL: %0d", errors);
    $finish;
  end

endmodule
