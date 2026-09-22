`timescale 1 ns / 1 ns
// hx_eng_psram_tb.v — the copy engine against a model of the real PSRAM,
// through the same grant logic and address mux main.v uses (T5).
//
// This is the part hx_engine_tb.v cannot see: its PSRAM port is ideal.
// Here the two chips, the chip select on address bit 1, the byte lanes
// and the write strobe are modelled as the board has them.
module hx_eng_psram_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg  [15:0] alow = 16'h0000;
  reg         rd_start = 0, wr_end = 0;
  reg   [7:0] din = 8'h00;
  wire        scratch_hit, stage_hit, ereg_hit, busy;
  wire  [7:0] dout;
  integer     fails = 0;

  always #5.208 clk = ~clk;

  // ---- engine ----
  wire        e_req, e_we;
  wire [23:0] e_addr;
  wire [15:0] e_wdata, e_rdata;
  wire        e_ack, e_active;
  wire [15:0] eng_rom_dout;
  wire        eng_rom_we_n;

  hx_engine eng (.clk(clk), .addr_q(addr), .addr_low(alow), .rd_start(rd_start),
                 .wr_end(wr_end), .din(din), .scratch_hit(scratch_hit),
                 .stage_hit(stage_hit), .ereg_hit(ereg_hit), .dout(dout),
                 .psram_req(e_req), .psram_we(e_we), .psram_addr(e_addr),
                 .psram_wdata(e_wdata), .psram_rdata(e_rdata),
                 .psram_ack(e_ack), .busy(busy));

  wire [15:0] ROM_DATA;
  wire        e_aborts;
  reg         slot = 0;
  reg         sd_dma = 0;
  hx_eng_psram grant (.clk(clk), .slot(slot), .blocked(sd_dma),
                      .aborts_o(e_aborts), .req(e_req), .we(e_we),
                      .wdata(e_wdata), .rdata(e_rdata), .ack(e_ack),
                      .active(e_active), .rom_data_in(ROM_DATA),
                      .rom_data_out(eng_rom_dout), .rom_we_n(eng_rom_we_n));

  // ---- a SNES using the bus, as main.v presents it (T6) ----
  // A cycle every ~36 clocks. main.v hands the engine only cycles the SNES
  // is not using the cartridge for, pulsed at the cycle's start (one in
  // four here), never the tail of a cycle in use: an access that ran past
  // its cycle would collide with the next fetch, which is what killed the
  // CPU on the cart at rev 0.7.
  integer    cyc = 0, cycn = 0;
  always @(posedge clk) begin
    slot <= 1'b0;
    cyc  <= cyc + 1;
    if (cyc == 35) begin
      cyc  <= 0;
      cycn <= cycn + 1;
      if (!sd_dma) slot <= 1'b1;             // cycle end, as main.v grants it
    end
  end

  // ---- SD DMA bursts, which seize the whole bus ----
  integer sdcnt = 0;
  always @(posedge clk) begin
    sdcnt <= sdcnt + 1;
    if (sdcnt == 4000) sd_dma <= 1'b1;
    if (sdcnt == 4600) begin sd_dma <= 1'b0; sdcnt <= 0; end
  end

  // An access is granted at a cycle's end and runs into the next one by
  // design; it must still be short -- 8 clocks plus a little. Anything
  // longer is eating the next fetch's time, not merely overlapping its
  // setup.
  integer act_len = 0;
  always @(posedge clk) begin
    if (e_active) act_len <= act_len + 1; else act_len <= 0;
    if (act_len > 12) begin
      $display("FAIL an access ran far past its granted window");
      fails = fails + 1;
    end
  end

  // An access may only begin in a slot the SNES is not using: that is the
  // whole point of T6, and data alone would not catch losing it.
  reg act_d = 0, slot_d = 0;
  always @(posedge clk) begin
    slot_d <= slot;
    act_d  <= e_active;
    if (e_active & ~act_d & ~slot_d) begin
      $display("FAIL engine started an access outside a free slot");
      fails = fails + 1;
    end
  end

  // The engine must let go of the bus as soon as the SD DMA takes it. One
  // cycle of abort latency is allowed (and main.v gates the data drive on
  // SD_DMA_TO_ROM so even that cycle cannot collide); beyond that is a bug.
  reg sd_dma_d = 0;
  always @(posedge clk) begin
    sd_dma_d <= sd_dma;
    if (sd_dma & sd_dma_d & e_active) begin
      $display("FAIL engine still holding the bus during an SD DMA burst");
      fails = fails + 1;
    end
  end

  // ---- the address mux, exactly as main.v has it (engine share only) ----
  wire        ROM_ADDR0  = e_active ? 1'b0 : 1'b0;
  wire        ROM_ADDR22 = e_active ? e_addr[1] : 1'b0;
  wire [21:0] ROM_ADDR   = e_active ? e_addr[23:2] : 22'd0;
  wire        ROM_WE     = e_active ? eng_rom_we_n : 1'b1;
  wire        ROM_BHE    = e_active ? 1'b0 : ROM_ADDR0;
  wire        ROM_BLE    = e_active ? 1'b0 : ~ROM_ADDR0;
  wire        ROM_1CE    = ROM_ADDR22;
  wire        ROM_2CE    = ~ROM_ADDR22;
  wire        drive      = e_active & e_we;
  wire        ROM_OE     = drive;              // as main.v drives it
  assign ROM_DATA = drive ? eng_rom_dout : 16'bZ;

  // ---- two 16-bit PSRAM chips, selected by address bit 1 ----
  reg [15:0] chip0 [0:65535];
  reg [15:0] chip1 [0:65535];
  wire [15:0] q0 = chip0[ROM_ADDR[15:0]];
  wire [15:0] q1 = chip1[ROM_ADDR[15:0]];
  // The chip drives only with OE low, CE low and WE high.
  assign ROM_DATA = (ROM_OE | ~ROM_WE) ? 16'bZ
                  : (~ROM_1CE) ? q0 : (~ROM_2CE) ? q1 : 16'bZ;
  // Real parts sample the address and data at the strobe's rising edge and
  // need them stable across it. Sampling a few ns after the edge models
  // that, and catches a design that drops data and strobe together.
  always @(posedge ROM_WE) begin
    #1;
    if (~ROM_1CE) begin
      if (~ROM_BHE) chip0[ROM_ADDR[15:0]][15:8] = ROM_DATA[15:8];
      if (~ROM_BLE) chip0[ROM_ADDR[15:0]][7:0]  = ROM_DATA[7:0];
    end else if (~ROM_2CE) begin
      if (~ROM_BHE) chip1[ROM_ADDR[15:0]][15:8] = ROM_DATA[15:8];
      if (~ROM_BLE) chip1[ROM_ADDR[15:0]][7:0]  = ROM_DATA[7:0];
    end
    if (^ROM_DATA === 1'bx) begin
      $display("FAIL data not held across the write strobe (addr %h)", ROM_ADDR);
      fails = fails + 1;
    end
  end

  // byte P of PSRAM, as the rest of the core maps it
  function [7:0] psram_byte(input [23:0] p);
    reg [15:0] w;
    begin
      w = p[1] ? chip1[p[23:2]] : chip0[p[23:2]];
      psram_byte = p[0] ? w[7:0] : w[15:8];
    end
  endfunction
  task psram_set(input [23:0] p, input [7:0] v);
    begin
      if (p[1]) begin
        if (p[0]) chip1[p[23:2]][7:0] = v; else chip1[p[23:2]][15:8] = v;
      end else begin
        if (p[0]) chip0[p[23:2]][7:0] = v; else chip0[p[23:2]][15:8] = v;
      end
    end
  endtask

  always @(negedge ROM_WE)
    if (!e_active) begin
      $display("FAIL write strobe asserted outside an engine access");
      fails = fails + 1;
    end

  task check(input [255:0] what, input [63:0] got, input [63:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; alow = a[15:0]; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask

  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a; alow = a[15:0];
      @(negedge clk); rd_start = 1;
      @(negedge clk); rd_start = 0;
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  task job(input [23:0] src, input [23:0] dst, input [15:0] len,
           input [1:0] ssp, input [1:0] dsp, input [7:0] fillv, input [7:0] cmd);
    integer guard;
    begin
      wr(24'h003C10, src[7:0]);  wr(24'h003C11, src[15:8]); wr(24'h003C12, src[23:16]);
      wr(24'h003C13, dst[7:0]);  wr(24'h003C14, dst[15:8]); wr(24'h003C15, dst[23:16]);
      wr(24'h003C16, len[7:0]);  wr(24'h003C17, len[15:8]);
      wr(24'h003C18, {4'd0, dsp, ssp});
      wr(24'h003C19, fillv);
      wr(24'h003C1A, cmd);
      guard = 0;
      while (busy && guard < 200000) begin @(negedge clk); guard = guard + 1; end
      if (guard >= 200000) begin
        $display("FAIL job never finished (busy stuck)"); fails = fails + 1;
      end
    end
  endtask

  reg [7:0] b;
  integer   i;
  function [7:0] pat(input integer k);
    pat = (k * 5 + 1) & 8'hFF;
  endfunction

  initial begin
    for (i = 0; i < 65536; i = i + 1) begin chip0[i] = 16'h0000; chip1[i] = 16'h0000; end
    for (i = 0; i < 256; i = i + 1) psram_set(24'h010000 + i, pat(i));
    repeat (4) @(negedge clk);

    // ---- PSRAM -> scratch, through the real lanes ----
    job(24'h010000, 24'h000000, 16'd256, 2'd0, 2'd1, 8'h00, 8'h01);
    for (i = 0; i < 256; i = i + 1) begin
      rd(24'h003400 + i, b);
      if (b !== pat(i)) begin
        $display("FAIL psram -> scratch at %0d: got %h want %h", i, b, pat(i));
        fails = fails + 1;
        i = 256;                       // one report is enough
      end
    end

    // ---- scratch -> PSRAM ----
    job(24'h000000, 24'h020000, 16'd256, 2'd1, 2'd0, 8'h00, 8'h01);
    for (i = 0; i < 256; i = i + 1)
      if (psram_byte(24'h020000 + i) !== pat(i)) begin
        $display("FAIL scratch -> psram at %0d: got %h want %h",
                 i, psram_byte(24'h020000 + i), pat(i));
        fails = fails + 1;
        i = 256;
      end

    // ---- fill PSRAM ----
    job(24'h000000, 24'h030000, 16'd64, 2'd0, 2'd0, 8'h5A, 8'h02);
    for (i = 0; i < 64; i = i + 1)
      if (psram_byte(24'h030000 + i) !== 8'h5A) begin
        $display("FAIL fill psram at %0d", i); fails = fails + 1; i = 64;
      end
    check("fill stopped at the length", psram_byte(24'h030040), 8'h00);

    // ---- PSRAM -> PSRAM ----
    job(24'h010000, 24'h028000, 16'd256, 2'd0, 2'd0, 8'h00, 8'h01);
    for (i = 0; i < 256; i = i + 1)
      if (psram_byte(24'h028000 + i) !== pat(i)) begin
        $display("FAIL psram -> psram at %0d", i); fails = fails + 1; i = 256;
      end

    // ---- the bus must be free again once a job is done ----
    check("engine idle after the jobs", {busy, e_active, e_req}, 3'b000);

    if (fails == 0) $display("PASS: hx_eng_psram directed test");
    else            $display("FAIL: %0d checks failed", fails);
    $finish;
  end
endmodule
