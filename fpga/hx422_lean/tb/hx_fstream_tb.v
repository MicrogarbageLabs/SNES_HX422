`timescale 1 ns / 1 ns
// hx_fstream_tb.v — the FMV stream port (rev 0.36) with the real arbiter, a
// timed SRAM, a mixer that keeps asking and SD DMA bursts landing elsewhere
// on the second bus.
//
// Checked: the byte stream the SNES reads is exactly the records' payloads
// in order (padding skipped, the ring wrapping, slots rewritten behind it as
// an ARM would); one pop per port read and none for any other read; DMA-rate
// reads never underrun; fetching stops at GRANT and never reads padding; a
// seek with a fetch in flight empties the FIFO and restarts cleanly; an empty
// read returns $00 and counts; the instruments and register read-back.
module hx_fstream_tb;
  reg         clk = 0;
  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0, rd_start = 0, rd_end = 0;
  reg   [7:0] din = 8'h00;
  wire        data_hit, reg_hit;
  wire  [7:0] dout;
  integer     fails = 0;

  always #5.208 clk = ~clk;              // 96 MHz

  wire        b2_req, b2_ack;
  wire [18:0] b2_addr;
  wire  [7:0] b2_rdata;

  hx_fstream dut (.clk(clk), .addr_q(addr), .rd_start(rd_start), .rd_end(rd_end),
                  .wr_end(wr_end), .din(din), .data_hit(data_hit), .reg_hit(reg_hit),
                  .dout(dout), .b2_req(b2_req), .b2_addr(b2_addr), .b2_ack(b2_ack),
                  .b2_rdata(b2_rdata));

  // ---- the second bus: arbiter, SRAM, a busy mixer, SD bursts ----
  reg         mx_req = 0;
  reg  [18:0] mx_addr = 19'd0;
  wire        mx_ack;
  wire  [7:0] mx_rdata;
  reg         sd_active = 0, sd_we_n = 1;
  reg  [18:0] sd_addr = 19'd0;
  reg   [7:0] sd_data = 8'd0;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;
  wire        s_hit;
  wire  [7:0] s_dout;

  hx_sram2 bus (.clk(clk), .addr_q(addr), .wr_end(wr_end), .din(din),
    .reg_hit(s_hit), .dout(s_dout),
    .sd_active(sd_active), .sd_addr(sd_addr), .sd_data(sd_data), .sd_we_n(sd_we_n),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(1'b0), .mx_wdata(8'd0), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .mv_req(1'b0), .mv_addr(19'd0), .mv_data(8'd0), .mv_ack(),
    .fs_req(b2_req), .fs_addr(b2_addr), .fs_ack(b2_ack), .fs_rdata(b2_rdata),
    .ae_req(1'b0), .ae_addr(19'd0), .ae_ack(), .ae_rdata(), .ae_we(1'b0), .ae_wdata(8'd0),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  // the mixer: a request every so often, held until its ack
  reg [15:0] mxc = 16'h1234;
  always @(posedge clk) begin
    mxc <= mxc * 16'd25173 + 16'd13849;
    if (mx_ack) mx_req <= 1'b0;
    else if (~mx_req && mxc[9:7] == 3'd3) begin
      mx_req  <= 1'b1;
      mx_addr <= {4'hF, mxc[14:0]};       // above the ring
    end
  end

  // SD DMA: 512-byte blocks into a scratch area, a byte every 8 clocks, one
  // block every 30,000 clocks: 1.6 MB/s, about twice the real stream
  reg sd_on = 0;
  integer sdc = 0, sdn = 0;
  always @(posedge clk) begin
    if (!sd_on) begin
      sd_active <= 0; sd_we_n <= 1; sdc <= 0; sdn <= 0;
    end else begin
      sdc <= sdc + 1;
      if (sdc >= 1000 && sdc < 1000 + 512 * 8) begin
        sd_active <= 1;
        case ((sdc - 1000) % 8)
          0: begin sd_addr <= 19'h60000 + sdn[8:0]; sd_data <= sdn[7:0] ^ 8'hA5; sd_we_n <= 1'b1; end
          3: sd_we_n <= 1'b0;
          6: begin sd_we_n <= 1'b1; sdn <= sdn + 1; end
          default: ;
        endcase
      end else begin
        sd_active <= 0; sd_we_n <= 1;
      end
      if (sdc == 30000) begin sdc <= 0; sdn <= 0; end
    end
  end

  // ---- the ring ----
  localparam [18:0] BASE   = 19'h20000;
  localparam integer STRIDE = 1100, LEN = 1000, SLOTS = 3;
  localparam [18:0] RING_END = BASE + STRIDE * SLOTS;

  function [7:0] pat(input integer r, input integer k);    // record r, byte k
    pat = ((r * 37) ^ (k * 5) ^ (k >> 7) ^ 8'h3C) & 8'hFF;
  endfunction
  task put_record(input integer r);       // the ARM writes record r into its slot
    integer k, s;
    begin
      s = r % SLOTS;
      for (k = 0; k < STRIDE; k = k + 1)
        mem.mem[BASE + s * STRIDE + k] = (k < LEN) ? pat(r, k) : 8'hEE;   // padding: poison
    end
  endtask

  // every fetch must land inside a record's payload
  always @(posedge clk) if (b2_req & b2_ack) begin
    if (b2_addr < BASE || b2_addr >= RING_END || ((b2_addr - BASE) % STRIDE) >= LEN) begin
      $display("FAIL fetched %h: outside every payload", b2_addr); fails = fails + 1;
    end
  end
  integer fetches = 0;
  always @(posedge clk) if (b2_req & b2_ack) fetches = fetches + 1;

  // ---- SNES bus cycles ----
  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask
  // one read, the way the DMA's 8-master-cycle access looks from 96 MHz:
  // address, the strobe falls, the byte is sampled, the strobe rises. A
  // byte every ~36 clocks.
  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a;
      repeat (3) @(negedge clk);
      rd_start = 1; @(negedge clk); rd_start = 0;
      repeat (12) @(negedge clk);
      d = dout;
      rd_end = 1; @(negedge clk); rd_end = 0;
      repeat (16) @(negedge clk);
    end
  endtask
  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      $display("FAIL %0s: got %h want %h", what, got, want); fails = fails + 1;
    end
  endtask
  task rd16(input [23:0] a, output [15:0] v);
    reg [7:0] lo, hi;
    begin rd(a, lo); rd(a + 1, hi); v = {hi, lo}; end
  endtask
  task seek_to(input [18:0] a);
    begin wr(24'h003C4A, a[7:0]); wr(24'h003C4B, a[15:8]); wr(24'h003C4C, {5'd0, a[18:16]}); end
  endtask

  // ---- stream records r0..r1-1 from the port, rewriting slots behind ----
  // The ARM model: record r is written (and granted) once record r - SLOTS
  // has been read out completely. Reads alternate between a fixed address
  // (vblank DMA) and an incrementing one (HDMA indirect).
  reg  [7:0] grant = 0;
  integer    bad = 0;
  reg [15:0] low_mid;                   // the low-water mark before the tail drains
  task stream(input integer r0, input integer r1);
    integer r, k, wrote;
    reg [7:0] b;
    begin
      wrote = r0 + SLOTS;
      if (wrote > r1) wrote = r1;
      for (r = r0; r < r1; r = r + 1) begin
        for (k = 0; k < LEN; k = k + 1) begin
          rd((k & 64) ? (24'h336000 + (k % 768)) : 24'hB37FFF, b);
          if (b !== pat(r, k)) begin
            if (bad < 5) $display("FAIL record %0d byte %0d: got %h want %h", r, k, b, pat(r, k));
            bad = bad + 1;
          end
        end
        if (r == r1 - SLOTS) begin reg [7:0] lo, hi; rd(24'h003C52, lo); rd(24'h003C53, hi); low_mid = {hi, lo}; end
        if (wrote < r1) begin               // slot r % SLOTS is free again
          put_record(wrote); wrote = wrote + 1;
          grant = grant + 1; wr(24'h003C4D, grant);
        end
      end
    end
  endtask

  reg  [7:0] b;
  reg [15:0] v;
  integer    i, p0;

  initial begin
    for (i = 0; i < 524288; i = i + 1) mem.mem[i] = 8'h00;
    for (i = 0; i < SLOTS; i = i + 1) put_record(i);
    repeat (4) @(negedge clk);

    wr(24'h003C72, 8'd6);               // the model's floor (games set 5: the model is pessimistic)

    // ---- configure; registers read back ----
    wr(24'h003C40, BASE[7:0]);  wr(24'h003C41, BASE[15:8]);  wr(24'h003C42, {5'd0, BASE[18:16]});
    wr(24'h003C43, RING_END[7:0]); wr(24'h003C44, RING_END[15:8]); wr(24'h003C45, {5'd0, RING_END[18:16]});
    wr(24'h003C46, STRIDE & 255); wr(24'h003C47, STRIDE >> 8);
    wr(24'h003C48, LEN & 255);    wr(24'h003C49, LEN >> 8);
    rd(24'h003C44, b); check("ring end mid reads back", b, RING_END[15:8]);
    rd16(24'h003C46, v); check("stride reads back", v, STRIDE);
    rd16(24'h003C48, v); check("length reads back", v, LEN);

    // ---- grant 2 records: fetching stops there, and never reads padding ----
    seek_to(BASE);
    grant = 2; wr(24'h003C4D, grant);
    repeat (40000) @(negedge clk);
    check("fetches stop at the grant", fetches, 2000);
    rd(24'h003C4D, b); check("records started", b, 2);
    rd16(24'h003C50, v); check("level after the fill", v, 2000);
    rd(24'h003C4F, b); check("level / 8", b, 2000 / 8);

    // ---- no pop for reads beside the port, or of registers ----
    rd(24'h335FFF, b); rd(24'h338000, b); rd(24'h346000, b); rd(24'h003C40, b);
    rd16(24'h003C50, v); check("other reads don't pop", v, 2000);
    @(negedge clk); addr = 24'h335FFF; @(negedge clk); check("no hit at $33:5FFF", data_hit, 0);
    @(negedge clk); addr = 24'h336000; @(negedge clk); check("hit at $33:6000", data_hit, 1);
    @(negedge clk); addr = 24'hB37FFF; @(negedge clk); check("hit at $B3:7FFF", data_hit, 1);
    @(negedge clk); addr = 24'h736000; @(negedge clk); check("no hit with A22 set ($73)", data_hit, 0);

    // ---- stream 10 records through a 3-slot ring at DMA rate, under load ----
    wr(24'h003C4E, 8'h01);                 // clear the instruments
    rd16(24'h003C56, v); p0 = v;
    grant = 3; wr(24'h003C4D, grant);      // records 0-2 are in their slots
    sd_on = 1;
    bad = 0;
    stream(0, 10);
    sd_on = 0;
    if (bad) begin $display("FAIL %0d stream bytes wrong", bad); fails = fails + 1; end
    rd(24'h003C4E, b); check("no underrun at DMA rate", b & 8'h01, 0);
    rd16(24'h003C54, v); check("underrun count", v, 0);
    rd16(24'h003C56, v); check("one pop per port read", (v - p0) & 16'hFFFF, (10 * LEN) & 16'hFFFF);
    $display("  low-water mark while records were granted ahead: %0d bytes", low_mid);
    if (low_mid < 512) begin $display("FAIL the FIFO ran low (%0d) at DMA rate", low_mid); fails = fails + 1; end
    rd16(24'h003C50, v); check("empty at the end", v, 0);

    // ---- reading past the end: $00 and an underrun ----
    rd(24'h336000, b); check("empty read returns $00", b, 8'h00);
    rd(24'h003C4E, b); check("underrun flag", b & 8'h01, 1);
    rd16(24'h003C54, v); check("underrun count", v, 1);
    wr(24'h003C4E, 8'h01);
    rd(24'h003C4E, b); check("underrun flag clears", b & 8'h01, 0);

    // ---- a seek with a fetch in flight: empty, restart at record 13 ----
    for (i = 10; i < 13; i = i + 1) put_record(i);   // slots 1, 2, 0
    seek_to(BASE + (10 % SLOTS) * STRIDE);
    grant = 3; wr(24'h003C4D, grant);
    for (i = 0; i < 200; i = i + 1) rd(24'h336000, b);   // part of record 10
    wait (b2_req);                         // a fetch is in flight right now
    put_record(13);                        // into slot 1, record 10's
    grant = 0; wr(24'h003C4D, grant);   // nothing granted: the FIFO stays empty
    seek_to(BASE + (13 % SLOTS) * STRIDE);
    rd(24'h003C4E, b);
    rd16(24'h003C50, v); check("the seek emptied the FIFO", v, 0);
    grant = 1; wr(24'h003C4D, grant);
    bad = 0;
    for (i = 0; i < LEN; i = i + 1) begin
      rd(24'h336000, b);
      if (b !== pat(13, i)) begin
        if (bad < 5) $display("FAIL after the seek, byte %0d: got %h want %h", i, b, pat(13, i));
        bad = bad + 1;
      end
    end
    if (bad) fails = fails + 1;
    rd(24'h003C4D, b); check("started count restarts at a seek", b, 1);

    if (mem.violations) begin $display("FAIL %0d SRAM timing violations", mem.violations); fails = fails + 1; end
    if (fails == 0) $display("PASS hx_fstream: %0d stream bytes, padding skipped, ring wrapped, seek and underrun", 10 * LEN + LEN);
    else $display("FAIL hx_fstream: %0d failures", fails);
    $finish;
  end

  initial begin #200_000_000; $display("FAIL timeout"); $finish; end
endmodule
