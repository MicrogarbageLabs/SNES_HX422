`timescale 1 ns / 1 ns
// (the tick is a register: the reader acts on it one clock after it rises, so the outputs are read a clock later)
// hx_pcm_tb.v -- the 3D core's music reader (hx_pcm.v): the ARM's frames through the ring, the frame tick,
// the memory port, a stall, and a restart.
//   iverilog -g2012 -o hx_pcm_sim hx_pcm_tb.v ../hx_pcm.v && vvp -n hx_pcm_sim
// Frame i is written by the ARM's side as left = 17 i - 3000, right = 3000 - 11 i (16-bit signed), at ring slot
// i mod 32, base $10000. The ARM writes frames as the reader consumes them (a few ahead), except in a stall,
// where it writes nothing for seven ticks. Checks: each output tick plays the next frame in order or silence;
// silence only in the stall (and the ticks after it, while the reader catches up); the underrun counter equals
// the silent ticks; the read index counts the frames played; a disable silences at once and a re-enable starts
// again from frame 0.
module hx_pcm_tb;
  reg         clk = 1'b0;
  always #5 clk = ~clk;                 // 100 MHz; the core's 96 MHz changes nothing here

  reg  [23:0] addr_q = 24'd0;
  reg         wr_end = 1'b0;
  reg   [7:0] din = 8'd0;
  wire        reg_hit;
  wire  [7:0] dout;
  reg         tick = 1'b0;
  wire        mix_en;
  wire signed [15:0] out_l, out_r;
  wire        mx_req;
  wire [18:0] mx_addr;
  wire        mx_we;
  wire  [7:0] mx_wdata;
  reg         ack = 1'b0;
  reg   [7:0] rdata = 8'd0;
  reg         mcu_wr_we = 1'b0;
  reg         mcu_wr_lane = 1'b0;
  reg  [19:0] mcu_wr_val = 20'd0;
  wire [19:0] rd0, rd1;

  hx_pcm dut (
    .clk(clk), .addr_q(addr_q), .wr_end(wr_end), .din(din), .reg_hit(reg_hit), .dout(dout),
    .tick(tick), .mix_en(mix_en), .out_l(out_l), .out_r(out_r),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(mx_we), .mx_wdata(mx_wdata),
    .mx_ack_in(ack), .mx_rdata(rdata),
    .mcu_wr_we(mcu_wr_we), .mcu_wr_lane(mcu_wr_lane), .mcu_wr_val(mcu_wr_val), .rd0(rd0), .rd1(rd1));

  // ---- the frame tick: one pulse every 2048 clocks ----
  integer tc = 0;
  always @(posedge clk) begin
    if (tc == 2047) begin tc <= 0; tick <= 1'b1; end
    else begin tc <= tc + 1; tick <= 1'b0; end
  end

  // ---- the memory port: a byte a request, 10 clocks on ----
  reg [7:0] mem [0:524287];
  reg       pend = 1'b0;
  integer   cnt = 0, nreq = 0;
  reg [18:0] ma = 19'd0;
  always @(posedge clk) begin
    ack <= 1'b0;
    if (mx_req && !pend && !ack) begin
      pend <= 1'b1; cnt <= 0; ma <= mx_addr; nreq <= nreq + 1;
    end else if (pend) begin
      cnt <= cnt + 1;
      if (cnt == 9) begin
        pend <= 1'b0; ack <= 1'b1; rdata <= mem[ma];
      end
    end
  end

  integer fails = 0, checks = 0;
  task check(input integer ok, input [8*40-1:0] what);
    begin
      checks = checks + 1;
      if (!ok) begin fails = fails + 1; if (fails <= 10) $display("  FAIL: %0s", what); end
    end
  endtask

  // ---- the bus: a write and a read through the register window ----
  task bus_wr(input [15:0] address, input [7:0] value);
    begin
      @(negedge clk);
      addr_q = {8'h00, address}; din = value; wr_end = 1'b1;
      @(negedge clk);
      wr_end = 1'b0;
    end
  endtask
  task bus_rd(input [15:0] address, output [7:0] value);
    begin
      @(negedge clk);
      addr_q = {8'h00, address};
      @(negedge clk);
      @(negedge clk);
      value = dout;
    end
  endtask

  // ---- the ARM's side: frames into the ring, the write index over SPI ----
  integer wr_model = 0;
  task put_frame(input integer i);
    integer slot, base;
    reg [15:0] l, r;
    begin
      slot = i % 32; base = 65536 + 4 * slot;
      l = 17 * i - 3000; r = 3000 - 11 * i;
      mem[base] = l[7:0]; mem[base + 1] = l[15:8];
      mem[base + 2] = r[7:0]; mem[base + 3] = r[15:8];
    end
  endtask
  task write_to(input integer target);
    begin
      while (wr_model < target) begin
        @(negedge clk);
        put_frame(wr_model);
        wr_model = wr_model + 1;
        mcu_wr_val = wr_model; mcu_wr_lane = 1'b0; mcu_wr_we = 1'b1;
        @(negedge clk);
        mcu_wr_we = 1'b0;
      end
    end
  endtask

  // ---- the run ----
  integer k, n, i, zeros = 0, delivered = 0, bad = 0, zero_lo = 99, zero_hi = -1, expect_next = 0;
  reg signed [15:0] rl [0:127];
  reg signed [15:0] rr [0:127];
  reg [7:0] v, und_read;
  integer id;

  initial begin
    for (i = 0; i < 524288; i = i + 1) mem[i] = 8'hEE;
    bus_wr(16'h3CE0, 8'h00); bus_wr(16'h3CE1, 8'h00); bus_wr(16'h3CE2, 8'h01);   // base $10000
    bus_wr(16'h3CE3, 8'd32); bus_wr(16'h3CE4, 8'd0);  bus_wr(16'h3CE5, 8'd0);     // size 32 frames
    bus_wr(16'h3C9A, 8'h00); bus_wr(16'h3C9B, 8'h01);                             // master 256 = 1.0
    write_to(4);
    @(posedge tick); repeat (200) @(posedge clk);
    bus_wr(16'h3C99, 8'h01);                                                      // enable
    for (k = 1; k <= 60; k = k + 1) begin
      @(posedge tick); @(posedge clk); #1;
      rl[k] = out_l; rr[k] = out_r;
      if (k < 20 || k >= 27) write_to(k + 4);                                     // the ARM, a few ahead
    end
    check(mix_en == 1'b1, "the DAC is enabled");
    // decode: each tick is silence (both zero) or the next frame in order
    for (k = 1; k <= 60; k = k + 1) begin
      if (rl[k] == 0 && rr[k] == 0) begin
        zeros = zeros + 1;
        if (k < zero_lo) zero_lo = k;
        if (k > zero_hi) zero_hi = k;
      end else begin
        id = (rl[k] + 3000) / 17;
        if (rl[k] != 17 * expect_next - 3000 || rr[k] != 3000 - 11 * expect_next) begin
          bad = bad + 1;
          if (bad <= 10) $display("  tick %0d: left %0d right %0d, expected frame %0d", k, rl[k], rr[k], expect_next);
        end
        expect_next = expect_next + 1;
        delivered = delivered + 1;
      end
    end
    check(bad == 0, "every played frame is the next one in order");
    check(zeros > 0 && zeros <= 12, "a stall shows as a few silent ticks");
    check(zero_lo >= 20 && zero_hi <= 34, "silence only in and just after the stall");
    bus_rd(16'h3CA6, und_read);
    check(und_read == zeros, "the underrun counter equals the silent ticks");
    bus_rd(16'h3CA3, v);
    check(v == delivered[7:0], "the read index counts the frames played");
    $display("  %0d ticks: %0d frames played in order, %0d silent (ticks %0d..%0d), underruns %0d, memory requests %0d",
             60, delivered, zeros, zero_lo, zero_hi, und_read, nreq);

    // disable: silent at once; re-enable: from frame 0 again, the ARM starting over
    bus_wr(16'h3C99, 8'h00);
    @(posedge tick); @(posedge clk); #1;
    check(out_l == 0 && out_r == 0 && mix_en == 1'b0, "disabled: silent and the DAC off");
    wr_model = 0; mcu_wr_val = 0; mcu_wr_lane = 1'b0; mcu_wr_we = 1'b1; @(negedge clk); mcu_wr_we = 1'b0;
    write_to(3);
    bus_wr(16'h3C99, 8'h01);
    expect_next = 0; bad = 0;
    for (k = 1; k <= 6; k = k + 1) begin
      @(posedge tick); @(posedge clk); #1;
      if (out_l != 0 || out_r != 0) begin
        if (out_l != 17 * expect_next - 3000 || out_r != 3000 - 11 * expect_next) bad = bad + 1;
        expect_next = expect_next + 1;
      end
      if (k < 6) write_to(k + 4);
    end
    check(bad == 0 && expect_next >= 3, "a restart plays from frame 0, in order");
    $display("  restart: %0d frames played from frame 0 after the disable, %0d mismatches", expect_next, bad);

    if (fails == 0) $display("hx_pcm: %0d checks, 0 failed: PASS", checks);
    else $display("hx_pcm: %0d checks, %0d failed: FAIL", checks, fails);
    $finish;
  end
endmodule
