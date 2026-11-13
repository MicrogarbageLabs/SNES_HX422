`timescale 1 ns / 1 ns
// hx_3d_wrd_tb.v -- the 3D core's world reader (hx_3d_wrd.v) against a timed PSRAM: random seeks (odd and even
// places), fields of 1-16 bits, steps to the next byte, with the MCU's slot coming and going and the SD DMA
// seizing the bus; every field must be the memory's bits. The PSRAM's word is good only once its address has
// been driven CYCLE_LEN clocks (X before: a field read early fails).
//   iverilog -g2012 -o hx_3d_wrd_sim hx_3d_wrd_tb.v ../hx_3d_wrd.v
//   vvp -n hx_3d_wrd_sim [+seed=N] [+fields=N] [+free] [+break]
//     +free: the bus always the reader's, no seeks: the rate (clocks a field, bits a clock)
//     +break: a bit of the words read is wrong for a while (the check must fail)
module hx_3d_wrd_tb;
  localparam CYC = 4'd7;
  reg clk = 0;
  always #5 clk = ~clk;

  reg         sk = 0, take = 0, al = 0, slot = 1, blocked = 0;
  reg  [23:0] sk_addr = 24'd0;
  reg   [4:0] n = 5'd1;
  wire        ok, active;
  wire [15:0] q;
  wire [23:0] pa;
  reg  [15:0] mem [0:65535];
  integer     act = 0;
  reg         bad = 0;                                     // (+break: a bit of a word read wrong, once)
  wire [15:0] rd = (active && act >= CYC) ? mem[pa[16:1]] ^ {15'd0, bad} : 16'hxxxx;

  hx_3d_wrd #(.CYCLE_LEN(CYC)) dut (.clk(clk), .sk(sk), .sk_addr(sk_addr), .n(n), .take(take), .al(al), .ok(ok), .q(q),
    .slot(slot), .blocked(blocked), .active(active), .psram_addr(pa), .rom_data_in(rd));

  always @(posedge clk) act <= active ? act + 1 : 0;

  integer seed = 1, fields = 200000, i, k, errs = 0, nsk = 0, nal = 0, clocks = 0, bits = 0, freerun = 0, brk = 0, blk = 0;
  reg [63:0] pos;                                          // the reference's place, bits
  reg [15:0] want;

  function [7:0] byte_at(input [23:0] a);
    byte_at = a[0] ? mem[a[16:1]][7:0] : mem[a[16:1]][15:8];
  endfunction
  function [15:0] bits_at(input [63:0] p, input integer nb);
    integer j; reg [7:0] by;
    begin
      bits_at = 16'd0;
      for (j = 0; j < nb; j = j + 1) begin
        by = byte_at((p + j) >> 3);
        bits_at[j] = by[(p + j) & 7];
      end
    end
  endfunction

  // the MCU's slot and the SD DMA, at random
  always @(posedge clk) if (!freerun) begin
    slot <= ($random(seed) & 7) != 0;
    if (blk > 0) begin blk <= blk - 1; blocked <= 1; end
    else begin blocked <= 0; if (($random(seed) & 1023) == 0) blk <= 5 + ($random(seed) & 31); end
  end

  always @(posedge clk) clocks <= clocks + 1;

  initial begin
    if (!$value$plusargs("seed=%d", seed)) seed = 1;
    if (!$value$plusargs("fields=%d", fields)) fields = 200000;
    freerun = $test$plusargs("free");
    brk = $test$plusargs("break");
    for (i = 0; i < 65536; i = i + 1) mem[i] = $random(seed);
    pos = 0;
    @(posedge clk); #1;
    sk_addr = 24'd0; sk = 1; @(posedge clk); #1; sk = 0;
    for (i = 0; i < fields; i = i + 1) begin
      k = $random(seed) & 255;
      if (brk && i == fields / 2) bad = 1;
      if (brk && i == fields / 2 + 40) bad = 0;
      if (!freerun && k < 6) begin                         // a seek, odd or even, within the first 64 K bytes less a margin
        sk_addr = {8'd0, $random(seed)} & 24'h00FFFF;
        if (sk_addr > 24'h00F000) sk_addr = sk_addr - 24'h002000;
        pos = {40'd0, sk_addr} << 3;
        sk = 1; @(posedge clk); #1; sk = 0; nsk = nsk + 1;
      end else if (!freerun && k < 16) begin               // on to the next byte
        pos = (pos + 7) & ~64'd7;
        al = 1; @(posedge clk); #1; al = 0; nal = nal + 1;
      end else begin
        n = 1 + ($random(seed) & 15);
        if ((pos >> 3) > 64'h1FF00) begin pos = 0; sk_addr = 24'd0; sk = 1; @(posedge clk); #1; sk = 0; end
        want = bits_at(pos, n);
        #1;
        while (!ok) begin @(posedge clk); #1; end
        if (q !== want) begin
          errs = errs + 1;
          if (errs < 10) $display("field %0d at bit %0d, %0d bits: %h, the memory's %h", i, pos, n, q, want);
        end
        take = 1; @(posedge clk); #1; take = 0;
        pos = pos + n; bits = bits + n;
      end
      if (!freerun && ($random(seed) & 15) == 0) repeat ($random(seed) & 7) @(posedge clk);
      #1;
    end
    $display("hx_3d_wrd_tb: %0d fields (%0d bits), %0d seeks, %0d steps to a byte, %0d clocks (%0d.%02d bits a clock): %0d wrong: %s",
             fields, bits, nsk, nal, clocks, bits / clocks, (bits * 100 / clocks) % 100, errs, errs ? "FAIL" : "PASS");
    $finish;
  end
endmodule
