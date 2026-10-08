`timescale 1 ns / 1 ps
// hx_dac_tb.v -- the lean DAC stage (G2): quiet until enabled, the frame
// tick's period, and what actually leaves on the serial line, decoded the
// way the DAC chip reads it: I2S, data on SCLK rising, the MSB one SCLK after
// the LRCK edge (stock's shifter), LRCK high = left.
module hx_dac_tb;
  reg clk = 0;
  always #5.208 clk = ~clk;

  reg               mix_en = 0;
  reg signed [15:0] mix_l = 16'sd0, mix_r = 16'sd0;
  wire sample_req, mclk, lrck, sclk, sdout;
  integer fails = 0;

  hx_dac dut (.clk(clk), .sample_req(sample_req), .mix_en(mix_en),
              .mix_l(mix_l), .mix_r(mix_r), .mclk_out(mclk), .lrck_out(lrck),
              .sclk_out(sclk), .sdout(sdout));

  // ---- the decoder: I2S. The first SCLK rise after an LRCK change carries
  // the LSB of the half that just ended, so that is when its word is whole.
  reg [15:0] sh = 0, word_l = 0, word_r = 0;
  reg        lr_s = 0;
  integer    nl = 0, nr = 0;
  reg [15:0] seen_l [0:63];
  always @(posedge sclk) begin
    sh = {sh[14:0], sdout};
    if (lrck != lr_s) begin
      if (lr_s) begin word_l = sh; if (nl < 64) seen_l[nl] = sh; nl = nl + 1; end
      else      begin word_r = sh; nr = nr + 1; end
      lr_s = lrck;
    end
  end

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  integer t0, t1, i, edges, k;
  reg ok;

  initial begin
    // ---- quiet before enable: no clocks, no data ----
    edges = 0;
    for (i = 0; i < 5000; i = i + 1) begin
      @(posedge clk);
      if (mclk | lrck | sclk | sdout) edges = edges + 1;
    end
    check("all four DAC lines idle before enable", edges, 0);

    // ---- the frame tick: every 2,048 clocks ----
    @(posedge sample_req); t0 = $time;
    @(posedge sample_req); t1 = $time;
    if ((t1 - t0) < 21300 || (t1 - t0) > 21360) begin
      $display("FAIL frame tick period %0d ns, want ~21,333", t1 - t0); fails = fails + 1;
    end

    // ---- a constant pair comes out exactly, left and right ----
    mix_l = 16'sh1234; mix_r = -16'sh5433;
    mix_en = 1;
    repeat (12) @(posedge sample_req);
    check("left word on the wire", word_l, 16'h1234);
    check("right word on the wire", word_r, 16'hABCD);

    // ---- a step is spread over four DAC frames by quarters ----
    mix_l = 16'sh0000;
    repeat (4) @(posedge sample_req);
    @(negedge clk) mix_l = 16'sh4000;
    nl = 0;
    repeat (4) @(posedge sample_req);
    ok = 0;
    for (k = 0; k + 3 < nl && k < 60; k = k + 1)
      if (seen_l[k] == 16'h1000 && seen_l[k+1] == 16'h2000 && seen_l[k+2] == 16'h3000 && seen_l[k+3] == 16'h4000) ok = 1;
    check("a step arrives as quarters: 1000 2000 3000 4000", ok, 1);

    if (fails == 0) $display("PASS hx_dac: idle until enabled, 46.875 kHz tick, words exact, 4x quarters");
    else            $display("FAIL hx_dac: %0d", fails);
    $finish;
  end
endmodule
