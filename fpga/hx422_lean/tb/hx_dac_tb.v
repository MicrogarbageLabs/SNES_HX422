`timescale 1 ns / 1 ns
// Does the DAC stay quiet until audio is enabled, and fade in when it is?
module dac_tb;
  reg clk = 0; always #5.208 clk = ~clk;
  reg [23:0] addr_q = 0; reg wr_end = 0; reg [7:0] din = 0;
  reg mix_en = 0; reg signed [15:0] mix_l = 16'sd8000, mix_r = -16'sd8000;
  wire dreg_hit, sample_req, mclk, lrck, sclk, sdout;
  wire [7:0] dout;
  hx_dac dac (.clk(clk), .addr_q(addr_q), .wr_end(wr_end), .din(din),
    .dreg_hit(dreg_hit), .dout(dout), .sample_req(sample_req),
    .mix_en(mix_en), .mix_l(mix_l), .mix_r(mix_r),
    .mclk_out(mclk), .lrck_out(lrck), .sclk_out(sclk), .sdout(sdout));

  integer fails = 0, i, act;
  initial begin
    // ---- before anything is enabled: every pin must sit still ----
    act = 0;
    for (i = 0; i < 40000; i = i + 1) begin
      @(posedge clk);
      if (mclk !== 1'b0 || lrck !== 1'b0 || sdout !== 1'b0) act = act + 1;
    end
    if (act != 0) begin
      $display("FAIL the DAC was driving its pins before audio was enabled (%0d cycles)", act);
      fails = fails + 1;
    end else $display("  ok  quiet before audio is enabled");

    // ---- enable the mixer: the clocks start and the gain ramps ----
    mix_en = 1;
    repeat (4000) @(posedge clk);
    act = 0;
    for (i = 0; i < 4000; i = i + 1) begin @(posedge clk); if (mclk) act = act + 1; end
    if (act == 0) begin
      $display("FAIL the clocks never started after audio was enabled");
      fails = fails + 1;
    end else $display("  ok  clocks run once audio is enabled");

    if (dac.fade >= 8'hF0) begin
      $display("FAIL the gain jumped to full instead of fading (%0d)", dac.fade);
      fails = fails + 1;
    end else $display("  ok  gain is still ramping shortly after enable (%0d of 255)", dac.fade);

    // about 11 ms to full scale
    repeat (1300000) @(posedge clk);
    if (dac.fade !== 8'hFF) begin
      $display("FAIL the gain never reached full scale (%0d)", dac.fade);
      fails = fails + 1;
    end else $display("  ok  gain reaches full scale");

    if (fails == 0) $display("DAC TB PASS"); else $display("DAC TB FAIL: %0d", fails);
    $finish;
  end
endmodule
