`timescale 1 ns / 1 ns
// ============================================================
//  hx_fstream.v — HX-422 FMV stream port (rev 0.36), for the two-layer FMV
//  (docs/fmv-2layer.md).
//
//  Reads the FMV record ring on the second bus (hx_sram2) in order into a
//  2 KB block-RAM FIFO, and hands it to the SNES one byte per read: ANY
//  read of the data port returns the next byte of the stream. The records
//  are laid out in the order the player uses them (tools/hx422_fmv2l_pack.c),
//  so the vblank DMA (fixed-address mode) and the siphon HDMA (indirect,
//  its pointers anywhere in the port) both just read on, and the 65816
//  never moves video data. Rate: the FIFO refills from the second bus
//  several times faster than a DMA drains it (2.68 MB/s); 2 KB covers
//  ~760 us of DMA with no refill at all.
//
//    $33:6000-7FFF  the data port (and the A22 mirror, $B3). Read only.
//
//  A read pops when it ENDS (the read strobe rising), so the byte stays on
//  the bus for the whole read; the address is taken when it starts. Only
//  DMA and HDMA should read the port: every read, from anything, pops.
//  A read with the FIFO empty returns $00 and counts as an underrun.
//
//  Fetching. Records sit in a ring: base, end (exclusive), a stride
//  between record starts, and a length (the payload, <= stride: the rest
//  is sector padding, skipped). SEEK sets the next record's address and
//  empties the FIFO. The engine then fetches whole records while the
//  records it has started trail GRANT, so the SNES grants only records
//  the ARM has finished writing.
//
//    $3C40-$3C42  R/W  ring base (19-bit byte address, low/mid/high)
//    $3C43-$3C45  R/W  ring end, exclusive
//    $3C46-$3C47  R/W  record stride
//    $3C48-$3C49  R/W  record length
//    $3C4A-$3C4C  R/W  SEEK: the next record's address; writing $3C4C
//                      empties the FIFO and zeroes the started count. It
//                      takes effect once a fetch in flight has landed
//                      (< 1 us); until then nothing new is fetched.
//    $3C4D        W    GRANT: the engine may start records while its
//                      started count (8-bit, wraps) differs from this
//                 R    records started since the seek
//    $3C4E        W    bit 0: clear the underrun flag and count, and set
//                      the low-water mark to the current level
//                 R    bit 0 underrun since the last clear (sticky),
//                      bit 1 a seek waiting, bit 2 fetching a record
//    $3C4F        R    the level / 8 (0-255)
//    $3C50-$3C51  R    the level in bytes (0-2048)
//    $3C52-$3C53  R    the low-water mark: the lowest level a read left
//    $3C54-$3C55  R    underruns since the last clear (saturates)
//    $3C56-$3C58  R    bytes popped since configuration (wraps): proves
//                      exactly one pop per read on the cart
//
//  BRINGUP = 0 (rev 0.54, the default; build-fpga -BringUp sets 1) leaves
//  out the low-water mark and the pop count, bring-up instruments: they
//  read 0. Rev 0.58 also leaves out the read-back of $3C40-$3C4D and the
//  level ($3C4F-$3C51), which only fs1_stream reads: they read 0. The
//  status ($3C4E) and the underrun count stay.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_fstream #(
  parameter BRINGUP = 1,                  // 0: no low-water mark or pop count (rev 0.54)
  parameter AW = 11                       // FIFO address bits: 2,048 bytes
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,       // decode timing
  input             rd_start,     // read strobe falling edge
  input             rd_end,       // read strobe rising edge
  input             wr_end,
  input       [7:0] din,
  output            data_hit,     // the data port: drive the bus
  output            reg_hit,
  output reg  [7:0] dout,

  // ---- the second bus (hx_sram2): hold req until ack; ack is one clock ----
  output            b2_req,
  output     [18:0] b2_addr,
  input             b2_ack,
  input       [7:0] b2_rdata
);

  localparam [AW:0] DEPTH = 1 << AW;

  // ---- decode ----------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  assign data_hit = sysbank & (addr_q[21:16] == 6'h33) & (addr_q[15:13] == 3'b011);
  wire   pg4 = sysbank & (addr_q[15:4] == 12'h3C4);
  wire   pg5 = sysbank & (addr_q[15:4] == 12'h3C5);
  assign reg_hit = pg4 | pg5;
  wire   reg_wr  = wr_end & pg4;

  // ---- registers ---------------------------------------------------------------
  reg [18:0] r_base = 19'd0, r_end = 19'd0, r_seek = 19'd0;
  reg [15:0] r_stride = 16'd0, r_len = 16'd0;
  reg  [7:0] r_grant = 8'd0;

  // ---- fetch state ---------------------------------------------------------------
  reg [18:0] rec = 19'd0;               // the next record's start
  reg [18:0] cur = 19'd0;               // the next byte to fetch
  reg [15:0] left = 16'd0;              // bytes of this record still to fetch
  reg  [7:0] started = 8'd0;
  reg        seek_pend = 1'b0;
  reg        req = 1'b0;                // a fetch in flight (held until ack)
  assign b2_req  = req;
  assign b2_addr = cur;

  // ---- the FIFO: memory, then a head register the SNES reads ---------------------
  reg  [7:0] mem [0:DEPTH-1];
  reg [AW-1:0] wp = {AW{1'b0}}, rp = {AW{1'b0}};
  reg   [AW:0] mcnt = {(AW+1){1'b0}}; // bytes in mem, not counting the head
  reg  [7:0] mq;
  reg  [7:0] head = 8'd0;
  reg        head_v = 1'b0, fetching = 1'b0;
  wire [AW:0] level = mcnt + {{AW{1'b0}}, head_v};

  // A byte is written on the clock it lands, the same edge that counts it,
  // so the earliest read of it (the next clock) sees it: no read-during-write.
  wire landed;
  always @(posedge clk) if (landed) mem[wp] <= b2_rdata;
  always @(posedge clk) mq <= mem[rp];

  // ---- instruments ------------------------------------------------------------------
  reg        armed = 1'b0;              // a port read has started
  reg        und_f = 1'b0;
  reg [15:0] und_n = 16'd0;
  reg [AW:0] low = DEPTH;
  reg [23:0] pops = 24'd0;

  wire pop    = rd_end & armed & head_v;
  wire under  = rd_end & armed & ~head_v;
  wire issue  = ~fetching & (~head_v | pop) & (mcnt != {(AW+1){1'b0}});
  assign landed = b2_ack & req & ~seek_pend;   // a seek waiting drops it
  wire flush  = seek_pend & ~req;

  always @(posedge clk) begin
    // ---- register writes ----
    if (reg_wr) begin
      case (addr_q[3:0])
        4'h0: r_base[7:0]    <= din;
        4'h1: r_base[15:8]   <= din;
        4'h2: r_base[18:16]  <= din[2:0];
        4'h3: r_end[7:0]     <= din;
        4'h4: r_end[15:8]    <= din;
        4'h5: r_end[18:16]   <= din[2:0];
        4'h6: r_stride[7:0]  <= din;
        4'h7: r_stride[15:8] <= din;
        4'h8: r_len[7:0]     <= din;
        4'h9: r_len[15:8]    <= din;
        4'hA: r_seek[7:0]    <= din;
        4'hB: r_seek[15:8]   <= din;
        4'hC: begin r_seek[18:16] <= din[2:0]; seek_pend <= 1'b1; end
        4'hD: r_grant        <= din;
        default: ;
      endcase
    end

    // ---- the SNES side: a read pops as it ends ----
    if (rd_start & data_hit) armed <= 1'b1;
    if (rd_end) armed <= 1'b0;
    if (pop) begin
      pops <= pops + 24'd1;
      if (level - 1'b1 < low) low <= level - 1'b1;
    end
    if (under) begin
      und_f <= 1'b1;
      if (und_n != 16'hFFFF) und_n <= und_n + 16'd1;
    end
    if (reg_wr & (addr_q[3:0] == 4'hE) & din[0]) begin
      und_f <= 1'b0;
      und_n <= 16'd0;
      low   <= level;
    end

    // ---- memory -> head ----
    if (pop) head_v <= 1'b0;
    if (issue) begin
      fetching <= 1'b1;
      rp <= rp + 1'b1;
    end
    if (fetching) begin
      fetching <= 1'b0;
      head     <= mq;
      head_v   <= 1'b1;
    end

    // ---- second bus -> memory ----
    if (b2_ack & req) req <= 1'b0;
    if (landed) begin
      wp   <= wp + 1'b1;
      cur  <= cur + 19'd1;
      left <= left - 16'd1;
    end
    mcnt <= mcnt + {{AW{1'b0}}, landed} - {{AW{1'b0}}, issue};

    if (flush) begin                    // the seek, once nothing is in flight
      seek_pend <= 1'b0;
      wp <= {AW{1'b0}}; rp <= {AW{1'b0}};
      mcnt <= {(AW+1){1'b0}};
      head_v <= 1'b0; fetching <= 1'b0;
      rec <= r_seek; left <= 16'd0; started <= 8'd0;
    end else if (~seek_pend) begin
      if (left == 16'd0) begin
        if ((started != r_grant) & (r_len != 16'd0)) begin   // start the next record
          cur     <= rec;
          left    <= r_len;
          started <= started + 8'd1;
          rec     <= (rec + {3'd0, r_stride} >= r_end) ? r_base : rec + {3'd0, r_stride};
        end
      end else if (~req & ~landed & (mcnt < DEPTH - 2)) begin
        req <= 1'b1;
      end
    end
  end

  // ---- read data -----------------------------------------------------------
  always @* begin
    dout = 8'h00;
    if (data_hit) dout = head_v ? head : 8'h00;
    else if (pg4 & (addr_q[3:0] == 4'hE)) dout = {5'd0, left != 16'd0, seek_pend, und_f};
    else if ((BRINGUP != 0) & pg4) begin
      case (addr_q[3:0])
        4'h0: dout = r_base[7:0];
        4'h1: dout = r_base[15:8];
        4'h2: dout = {5'd0, r_base[18:16]};
        4'h3: dout = r_end[7:0];
        4'h4: dout = r_end[15:8];
        4'h5: dout = {5'd0, r_end[18:16]};
        4'h6: dout = r_stride[7:0];
        4'h7: dout = r_stride[15:8];
        4'h8: dout = r_len[7:0];
        4'h9: dout = r_len[15:8];
        4'hA: dout = r_seek[7:0];
        4'hB: dout = r_seek[15:8];
        4'hC: dout = {5'd0, r_seek[18:16]};
        4'hD: dout = started;
        4'hF: dout = level[AW:3];
        default: ;
      endcase
    end else if (pg5) begin
      case (addr_q[3:0])
        4'h0: dout = (BRINGUP != 0) ? level[7:0] : 8'h00;
        4'h1: dout = (BRINGUP != 0) ? {{(15-AW){1'b0}}, level[AW:8]} : 8'h00;
        4'h2: dout = (BRINGUP != 0) ? low[7:0] : 8'h00;
        4'h3: dout = (BRINGUP != 0) ? {{(15-AW){1'b0}}, low[AW:8]} : 8'h00;
        4'h4: dout = und_n[7:0];
        4'h5: dout = und_n[15:8];
        4'h6: dout = (BRINGUP != 0) ? pops[7:0] : 8'h00;
        4'h7: dout = (BRINGUP != 0) ? pops[15:8] : 8'h00;
        4'h8: dout = (BRINGUP != 0) ? pops[23:16] : 8'h00;
        default: ;
      endcase
    end
  end

endmodule
