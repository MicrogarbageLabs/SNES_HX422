`timescale 1 ns / 1 ns
// ============================================================
//  hx_audio_real_tb.v — the filler at the duty cycle the cart gives it.
//
//  The directed bench opens the refill window for about a fifth of the
//  time. The console opens it for the length of the vblank handler, once
//  per video frame: roughly 200 us in 16.67 ms, which is 1.2%. This
//  reproduces that, with one voice at a real 22,050 Hz rather than the
//  step of 1.0 the exact-value checks need, and reports what the filler
//  actually managed per window.
// ============================================================
module hx_audio_real_tb;
  reg clk = 0;
  always #5.208 clk = ~clk;

  reg [23:0] addr_q = 0; reg wr_end = 0; reg [7:0] din = 0;
  wire areg_hit; wire [7:0] aud_dout;
  reg yield = 0, sample_req = 0;
  wire FILL_REQ, FILL_WE, FILL_ACK;
  wire [23:0] FILL_ADDR; wire [15:0] FILL_WDATA, FILL_RDATA;
  wire MIX_EN; wire signed [15:0] MIX_L, MIX_R;

  hx_audio #(.N(16), .CHW(4)) dut (
    .clk(clk), .addr_q(addr_q), .wr_end(wr_end), .din(din),
    .areg_hit(areg_hit), .dout(aud_dout), .yield(yield), .snes_dead(1'b0),
    .psram_req(FILL_REQ), .psram_we(FILL_WE), .psram_addr(FILL_ADDR),
    .psram_wdata(FILL_WDATA), .psram_rdata(FILL_RDATA), .psram_ack(FILL_ACK),
    .sample_req(sample_req), .mix_en(MIX_EN), .mix_l(MIX_L), .mix_r(MIX_R));

  wire e_active, eng_rom_we_n, aborts; wire [15:0] eng_rom_dout; wire [15:0] ROM_DATA;
  wire ARB_REQ, ARB_WE, ARB_ACK; wire [23:0] ARB_ADDR; wire [15:0] ARB_WDATA, ARB_RDATA;
  hx_psram_arb arb (.clk(clk),
    .r0_req(1'b0), .r0_we(1'b0), .r0_addr(24'd0), .r0_wdata(16'd0), .r0_ack(), .r0_rdata(),
    .r1_req(FILL_REQ), .r1_we(FILL_WE), .r1_addr(FILL_ADDR),
    .r1_wdata(FILL_WDATA), .r1_ack(FILL_ACK), .r1_rdata(FILL_RDATA),
    .p_req(ARB_REQ), .p_we(ARB_WE), .p_addr(ARB_ADDR), .p_wdata(ARB_WDATA),
    .p_ack(ARB_ACK), .p_rdata(ARB_RDATA), .p_active(e_active));

  hx_eng_psram #(.CYCLE_LEN(4'd7)) eng_psram (
    .clk(clk), .slot(1'b1), .blocked(1'b0), .aborts_o(aborts),
    .req(ARB_REQ), .we(ARB_WE), .wdata(ARB_WDATA), .rdata(ARB_RDATA),
    .ack(ARB_ACK), .active(e_active),
    .rom_data_in(ROM_DATA), .rom_data_out(eng_rom_dout), .rom_we_n(eng_rom_we_n));

  wire [21:0] ROM_ADDR = e_active ? ARB_ADDR[23:2] : 22'd0;
  wire ROM_ADDR22 = e_active ? ARB_ADDR[1] : 1'b0;
  wire ROM_WE = e_active ? eng_rom_we_n : 1'b1;
  wire drive = e_active & ARB_WE;
  wire ROM_OE = drive;
  assign ROM_DATA = drive ? eng_rom_dout : 16'bZ;
  reg [15:0] chip0 [0:65535]; reg [15:0] chip1 [0:65535];
  assign ROM_DATA = (ROM_OE | ~ROM_WE) ? 16'bZ
                  : (~ROM_ADDR22) ? chip0[ROM_ADDR[15:0]] : chip1[ROM_ADDR[15:0]];

  task wr(input [23:0] a, input [7:0] d);
    begin @(negedge clk); addr_q = a; din = d; wr_end = 1; @(negedge clk); wr_end = 0; end
  endtask
  task rd(input [23:0] a, output [7:0] d);
    begin @(negedge clk); addr_q = a; #1; d = aud_dout; end
  endtask

  integer k; reg [7:0] v, v2;
  integer fills0, fills1, ur0, ur1, vf;
  reg [23:0] p;

  // the vblank window: open WIN clocks in every 1,600,000 (16.67 ms)
  parameter integer WIN = 19200;            // ~200 us, an OAM DMA's worth
  reg [31:0] wt = 0;
  always @(posedge clk) begin
    wt <= (wt == 32'd1599999) ? 32'd0 : wt + 32'd1;
    yield <= (wt < WIN);
  end

  // the mixer's own frame tick, 46,875 Hz = every 2,048 clocks
  reg [10:0] st = 0;
  always @(posedge clk) begin
    st <= st + 11'd1;
    sample_req <= (st == 11'd0);
  end

  initial begin
    for (k = 0; k < 65536; k = k + 1) begin chip0[k] = 0; chip1[k] = 0; end
    for (k = 0; k < 20000; k = k + 1) begin
      p = 24'h001000 + k*2;
      if (p[1]) chip1[p[23:2]] = {k[7:0], k[15:8]};
      else      chip0[p[23:2]] = {k[7:0], k[15:8]};
    end
    repeat (100) @(posedge clk);

    wr(24'h003C40, 8'h01); wr(24'h003C42, 8'h01);
    wr(24'h003C41, 8'd2);
    wr(24'h003C30, 8'h00); wr(24'h003C31, 8'h10); wr(24'h003C32, 8'h00);
    wr(24'h003C33, 8'h00); wr(24'h003C34, 8'h40); wr(24'h003C35, 8'h00);  // 16384 samples
    // step for 22,050 Hz at 46,875: 0x786B in the top half of the fraction
    wr(24'h003C36, 8'h00); wr(24'h003C37, 8'h00);
    wr(24'h003C38, 8'h6B); wr(24'h003C39, 8'h78); wr(24'h003C3A, 8'h00);
    wr(24'h003C3B, 8'hFF); wr(24'h003C3C, 8'hFF); wr(24'h003C3D, 8'hFF);
    wr(24'h003C3E, 8'h00);
    wr(24'h003C3F, 8'h01);

    // let it run for ten video frames, then measure one frame's worth
    repeat (16000000) @(posedge clk);
    rd(24'h003C46, v); rd(24'h003C47, v2); fills0 = {v2, v};
    rd(24'h003C44, v); rd(24'h003C45, v2); ur0 = {v2, v};
    repeat (1600000) @(posedge clk);
    rd(24'h003C46, v); rd(24'h003C47, v2); fills1 = {v2, v};
    rd(24'h003C44, v); rd(24'h003C45, v2); ur1 = {v2, v};

    vf = fills1 - fills0; if (vf < 0) vf = vf + 65536;
    $display("fills in one video frame: %0d (one voice at 22050 Hz needs 368)", vf);
    $display("underruns in that frame : %0d", (ur1 - ur0 + 65536) % 65536);
    if (vf < 368) $display("RESULT: STARVED -- the filler cannot keep one voice fed");
    else if (((ur1 - ur0 + 65536) % 65536) != 0) $display("RESULT: UNDERRUNS despite enough fills");
    else $display("RESULT: OK");
    $finish;
  end
endmodule
