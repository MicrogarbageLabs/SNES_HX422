`timescale 1 ns / 1 ns
// ============================================================
//  hx_mover.v -- HX-422 PSRAM -> second-bus mover (rev 0.38), step 1 of
//  docs/sram-collision-sfx.md: copies a block of PSRAM into the 512 KB
//  SRAM on the second bus (hx_sram2), straight through. No window, no
//  block RAM: each PSRAM word read goes out as two SRAM byte writes.
//
//  Like the staging copier it replaces (removed at rev 0.37) it takes the
//  PSRAM bus for each access, in any cycle the MCU isn't using (main.v's
//  slot), so the 65816 must be off PSRAM while it runs: a short release,
//  started and polled by a WRAM routine with no ARM round trip. It yields
//  to the SD DMA, which seizes the whole bus, and repeats the read the DMA
//  interrupted (a read has no side effects). It reads up to two words
//  ahead of the SRAM writes, so the two buses work at once.
//
//    $3C10-$3C12  R/W  PSRAM source byte address, low/mid/high; bit 0 is
//                      ignored (PSRAM is read a word at a time)
//    $3C13-$3C15  R/W  SRAM destination, 19 bits (any byte address)
//    $3C16-$3C17  R/W  length in bytes, low/high; bit 0 is ignored (whole
//                      words), 0 moves nothing
//    $3C18        W    bit 0: start (ignored while busy). Source,
//                      destination and length are taken at the start, so
//                      the next job may be loaded while one runs.
//                 R    bit 0: busy
//    $3C19        R    retries: PSRAM reads the SD DMA interrupted (wraps)
//    $3C1A-$3C1B  R    bytes written by the job running or the last one
//    $3C1C-$3C1F  R    clocks (96 MHz) the last job took, start to its last
//                      byte written: the rate, measured on the cart
//
//  A job can also come from the job port (rev 0.42: the mixer's feeder, during
//  the 65816's feed pass): j_go with a source, destination and length starts
//  it as the register start does (a register start the same clock wins).
//
//  Its SRAM writes go through hx_sram2 below the SD/MCU write FIFO and the
//  mixer, so a stream refill or a sample fetch never waits behind it for
//  more than one byte.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_mover #(
  parameter [3:0] CYCLE_LEN = 4'd7
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,       // decode timing
  input             wr_end,
  input       [7:0] din,
  output            reg_hit,
  output reg  [7:0] dout,

  // ---- PSRAM ----
  input             slot,         // main.v: no MCU access running or pending
  input             blocked,      // the SD DMA has seized the bus
  output reg        active,       // drive the PSRAM address from psram_addr
  output     [23:0] psram_addr,   // byte address, bit 0 always 0
  input      [15:0] rom_data_in,  // [15:8] the even byte, [7:0] the odd one
  output            busy,

  // ---- the job port (rev 0.42) ----
  input             j_go,
  input      [23:0] j_src,
  input      [18:0] j_dst,
  input      [15:0] j_len,

  // ---- the second bus (hx_sram2): hold req until ack; ack is one clock ----
  output            b2_req,
  output     [18:0] b2_addr,
  output      [7:0] b2_data,
  input             b2_ack
);

  // ---- decode ------------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  assign reg_hit = sysbank & (addr_q[15:4] == 12'h3C1);
  wire   reg_wr  = wr_end & reg_hit;

  // ---- registers -----------------------------------------------------------------
  reg [23:0] r_src = 24'd0;
  reg [18:0] r_dst = 19'd0;
  reg [15:0] r_len = 16'd0;
  reg  [7:0] retries = 8'd0;
  reg [15:0] moved = 16'd0;              // bytes written this job
  reg [31:0] clocks = 32'd0, r_clocks = 32'd0;

  // ---- the job ---------------------------------------------------------------------
  reg        busy_r = 1'b0;
  reg [22:0] cur = 23'd0;                // PSRAM word address
  reg [14:0] rleft = 15'd0;              // words still to read
  reg [18:0] dcur = 19'd0;               // SRAM byte address
  reg [15:0] wleft = 16'd0;              // bytes still to write
  reg  [3:0] delay = 4'd0;

  // two words read ahead; the head goes out even byte first
  reg [15:0] fb0 = 16'd0, fb1 = 16'd0;
  reg  [1:0] fcnt = 2'd0;
  reg        half = 1'b0;                // the head's even byte is written

  assign busy       = busy_r;
  assign psram_addr = {cur, 1'b0};
  assign b2_req     = busy_r & (fcnt != 2'd0);
  assign b2_addr    = dcur;
  assign b2_data    = half ? fb0[7:0] : fb0[15:8];

  initial active = 1'b0;

  wire r_start = reg_wr & (addr_q[3:0] == 4'h8) & din[0] & ~busy_r & (r_len[15:1] != 15'd0);
  wire j_start = j_go & ~busy_r & ~r_start & (j_len[15:1] != 15'd0);
  wire start   = r_start | j_start;
  wire [23:0] s_src = j_start ? j_src : r_src;
  wire [18:0] s_dst = j_start ? j_dst : r_dst;
  wire [15:0] s_len = j_start ? j_len : r_len;
  wire push  = busy_r & active & ~blocked & (delay == 4'd0);
  wire pop   = b2_ack & half;            // the head's odd byte is written

  always @(posedge clk) begin
    if (reg_wr) begin
      case (addr_q[3:0])
        4'h0: r_src[7:0]   <= din;
        4'h1: r_src[15:8]  <= din;
        4'h2: r_src[23:16] <= din;
        4'h3: r_dst[7:0]   <= din;
        4'h4: r_dst[15:8]  <= din;
        4'h5: r_dst[18:16] <= din[2:0];
        4'h6: r_len[7:0]   <= din;
        4'h7: r_len[15:8]  <= din;
        default: ;
      endcase
    end

    if (start) begin
      busy_r <= 1'b1;
      cur    <= s_src[23:1];
      rleft  <= s_len[15:1];
      dcur   <= s_dst;
      wleft  <= {s_len[15:1], 1'b0};
      moved  <= 16'd0;
      clocks <= 32'd0;
      fcnt   <= 2'd0;
      half   <= 1'b0;
      active <= 1'b0;
    end else if (busy_r) begin
      clocks <= clocks + 32'd1;

      // ---- PSRAM: read ahead while there is room ----
      if (~active) begin
        if ((rleft != 15'd0) & (fcnt != 2'd2 | pop) & slot & ~blocked) begin
          active <= 1'b1;
          delay  <= CYCLE_LEN;
        end
      end else if (blocked) begin
        // the SD DMA took the bus mid-access: drop it and read it again
        active  <= 1'b0;
        retries <= retries + 8'd1;
      end else if (delay == 4'd0) begin
        active <= 1'b0;
        cur    <= cur + 23'd1;
        rleft  <= rleft - 15'd1;
      end else begin
        delay <= delay - 4'd1;
      end

      // ---- the buffer: push a word read, pop one written ----
      case ({push, pop})
        2'b10: begin
          if (fcnt == 2'd0) fb0 <= rom_data_in; else fb1 <= rom_data_in;
          fcnt <= fcnt + 2'd1;
        end
        2'b01: begin
          fb0  <= fb1;
          fcnt <= fcnt - 2'd1;
        end
        2'b11: begin
          // one read in flight, started with at most one word held, so a
          // push lands with fcnt 0 or 1 (0 cannot pop); the else is defensive
          if (fcnt == 2'd1) fb0 <= rom_data_in;
          else begin fb0 <= fb1; fb1 <= rom_data_in; end
        end
        default: ;
      endcase

      // ---- SRAM: a byte per ack ----
      if (b2_ack) begin
        half  <= ~half;
        dcur  <= dcur + 19'd1;
        moved <= moved + 16'd1;
        wleft <= wleft - 16'd1;
        if (wleft == 16'd1) begin
          busy_r   <= 1'b0;
          r_clocks <= clocks + 32'd1;
        end
      end
    end
  end

  // ---- read data ---------------------------------------------------------------------
  always @* begin
    case (addr_q[3:0])
      4'h0: dout = r_src[7:0];
      4'h1: dout = r_src[15:8];
      4'h2: dout = r_src[23:16];
      4'h3: dout = r_dst[7:0];
      4'h4: dout = r_dst[15:8];
      4'h5: dout = {5'd0, r_dst[18:16]};
      4'h6: dout = r_len[7:0];
      4'h7: dout = r_len[15:8];
      4'h8: dout = {7'd0, busy_r};
      4'h9: dout = retries;
      4'hA: dout = moved[7:0];
      4'hB: dout = moved[15:8];
      4'hC: dout = r_clocks[7:0];
      4'hD: dout = r_clocks[15:8];
      4'hE: dout = r_clocks[23:16];
      default: dout = r_clocks[31:24];
    endcase
  end

endmodule
