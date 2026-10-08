`timescale 1 ns / 1 ns
// ============================================================
//  hx_sram2.v -- the cart's second memory bus (G0): a 512 KB, 8-bit, 45 ns
//  SRAM that both MK2 and MK3 carry and the base core never drives.
//
//  Three ways in. The SD DMA (G1) is the one that ships; the other two are
//  bring-up:
//
//    SD DMA target 3  the ARM's offloaded file reads land here, at the
//                     MCU address, with stock's PSRAM write timing. Never
//                     touches PSRAM, so the 65816 keeps running throughout.
//                     While a block runs it owns the pins (a G1-level seize;
//                     the arbiter replaces it when the mixer arrives), so a
//                     window access or a self-test run in that time is
//                     undefined -- the test ROM does neither.
//
//    $3F:6000-7FFF  an 8 KB SNES window (and its A22 mirror, $BF). The
//                   page register picks which 8 KB of the 512 KB it shows,
//                   so SRAM2 address = {page[5:0], A[12:0]}. Reads and
//                   writes go straight through to the pins, exactly as the
//                   stock GSU core serves save RAM on these same pins.
//    $3C70-$3C7F    registers, including a built-in self-test that walks
//                   the whole chip at a programmable access length, so the
//                   bus's real speed is measured rather than assumed.
//
//  Registers:
//    +0  W: command, bit 0 = start the self-test
//        R: status, bit 0 busy, bit 1 a mismatch since the last start,
//           bit 2 the last run finished
//    +1  R/W mode: bits 1:0 pattern (0 address hash, 1 LFSR, 2 checkerboard
//        $55/$AA, 3 walking one), bit 2 invert, bit 3 verify only (skip
//        the write pass: checks what something else wrote)
//    +2  R/W access length in clocks, 3..15 (reset 7 = the GSU core's)
//    +3  R/W window page, 0..63
//    +4..6  R first failing address
//    +7  R expected byte there, +8 R the byte read
//    +9..A  R mismatch count, saturating at $FFFF
//    +B..C  R/W LFSR seed (0 is replaced by 1)
//    +D  R the self-test's state, for a hang
//    +E..F  R runs completed since configuration -- proves a run happened
//
//  SD DMA instruments, $3C80-$3C8F:
//    +0..2  R bytes the SD DMA has written here (W to +0: clear the counts)
//    +3     R SD DMA blocks that targeted this bus
//    +4..6  R the address of the last byte written
//
//  One access of length L, in clocks from the address going out:
//    write  data driven all L; WE low for clocks 1..L-2
//    read   OE low, sampled on the edge that ends clock L-1
//  The self-test owns the pins while it runs; the window is not served
//  then, and the test ROM only polls status.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_sram2 #(
  parameter AW = 19              // address bits the self-test walks; benches shrink it
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,          // SNES_DATA
  input             snes_write_n, // SNES_WRITE (synchronised, active low)
  input             snes_cpu_clk,
  output            win_hit,
  output            reg_hit,
  output reg  [7:0] dout,         // register reads

  // ---- SD DMA, target 3 (stock's PSRAM write timing) ----
  input             sd_active,    // SD_DMA_STATUS && target 3
  input      [18:0] sd_addr,      // MCU address: the DMA advances it
  input       [7:0] sd_data,
  input             sd_we_n,      // SD_DMA_SRAM_WE

  // ---- the pins, before main.v's tristate ----
  output     [18:0] ram_addr,
  output      [7:0] ram_dout,
  output            ram_drive,
  output            ram_we_n,
  output            ram_oe_n,
  input       [7:0] ram_din
);

  // ---- decode ------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  assign win_hit = sysbank & (addr_q[21:16] == 6'h3F) & (addr_q[15:13] == 3'b011);
  assign reg_hit = sysbank & ((addr_q[15:4] == 12'h3C7) | (addr_q[15:4] == 12'h3C8));
  wire   sd_page = addr_q[7];                                      // $3C8x

  // ---- registers ----------------------------------------------------------
  reg  [3:0] r_mode = 4'd0;
  reg  [3:0] r_len  = 4'd7;
  reg  [5:0] r_page = 6'd0;
  reg [15:0] r_seed = 16'h0001;

  reg        f_fail = 1'b0, f_done = 1'b0;
  reg [18:0] fail_addr = 19'd0;
  reg  [7:0] fail_exp = 8'd0, fail_got = 8'd0;
  reg [15:0] err_count = 16'd0;
  reg [15:0] runs = 16'd0;

  // ---- self-test ----------------------------------------------------------
  localparam S_IDLE = 2'd0, S_WRITE = 2'd1, S_READ = 2'd2;
  reg  [1:0] st = S_IDLE;
  reg [AW-1:0] a;               // address of the access in progress
  wire [18:0]  a19 = a;         // zero-extended for the pattern and the pins
  reg  [3:0] c;                 // clock within the access
  reg [15:0] lfsr;
  reg        start_req = 1'b0;

  // A read's byte is registered at the end of its access and compared on
  // the next clock, so the pin is never in the same cycle as the compare.
  reg        chk = 1'b0, fin = 1'b0;
  reg  [7:0] rd_q, exp_q;
  reg [18:0] a_q;

  wire busy = (st != S_IDLE) | chk;
  wire last = (c == r_len - 4'd1);

  // The pattern for address a. The address hash changes in at least one bit
  // whenever any single address bit flips, so a stuck or shorted address
  // line makes two cells alias and the read pass sees the later write.
  reg [7:0] pat;
  always @* begin
    case (r_mode[1:0])
      2'd0: pat = a19[7:0] ^ a19[15:8] ^ {5'd0, a19[18:16]};
      2'd1: pat = lfsr[7:0];
      2'd2: pat = a19[0] ? 8'hAA : 8'h55;
      default: pat = 8'h01 << a19[2:0];
    endcase
    if (r_mode[2]) pat = ~pat;
  end

  // 16-bit Galois LFSR, taps $B400: period 65,535
  wire [15:0] lfsr_next = {1'b0, lfsr[15:1]} ^ (lfsr[0] ? 16'hB400 : 16'h0000);
  wire [15:0] seed_ok   = (r_seed == 16'd0) ? 16'h0001 : r_seed;

  // ---- SD DMA instruments ---------------------------------------------------
  reg [23:0] sd_bytes = 24'd0;
  reg  [7:0] sd_blocks = 8'd0;
  reg [18:0] sd_last = 19'd0;
  reg        sd_we_q = 1'b1, sd_act_q = 1'b0;
  always @(posedge clk) begin
    sd_we_q  <= sd_we_n;
    sd_act_q <= sd_active;
    if (wr_end & reg_hit & sd_page & (addr_q[3:0] == 4'h0)) begin
      sd_bytes  <= 24'd0;
      sd_blocks <= 8'd0;
    end else begin
      if (sd_active & ~sd_we_n & sd_we_q) begin   // a write strobe starting
        sd_bytes <= sd_bytes + 24'd1;
        sd_last  <= sd_addr;
      end
      if (sd_active & ~sd_act_q) sd_blocks <= sd_blocks + 8'd1;
    end
  end

  always @(posedge clk) begin
    if (wr_end & reg_hit & ~sd_page) begin
      case (addr_q[3:0])
        4'h0: if (din[0]) start_req <= 1'b1;
        4'h1: r_mode <= din[3:0];
        4'h2: r_len  <= (din[3:0] < 4'd3) ? 4'd3 : din[3:0];
        4'h3: r_page <= din[5:0];
        4'hB: r_seed[7:0]  <= din;
        4'hC: r_seed[15:8] <= din;
        default: ;
      endcase
    end

    case (st)
      S_IDLE: if (start_req) begin
        start_req <= 1'b0;
        f_fail    <= 1'b0;
        f_done    <= 1'b0;
        err_count <= 16'd0;
        a    <= {AW{1'b0}};
        c    <= 4'd0;
        lfsr <= seed_ok;
        st   <= r_mode[3] ? S_READ : S_WRITE;
      end

      S_WRITE: begin
        c <= c + 4'd1;
        if (last) begin
          c    <= 4'd0;
          a    <= a + 1'b1;
          lfsr <= lfsr_next;
          if (&a) begin                       // whole chip written: verify it
            st   <= S_READ;
            lfsr <= seed_ok;
          end
        end
      end

      S_READ: begin
        c <= c + 4'd1;
        if (last) begin
          rd_q  <= ram_din;
          exp_q <= pat;
          a_q   <= a19;
          chk   <= 1'b1;
          fin   <= &a;
          c    <= 4'd0;
          a    <= a + 1'b1;
          lfsr <= lfsr_next;
          if (&a) st <= S_IDLE;
        end
      end

      default: st <= S_IDLE;
    endcase

    if (chk) begin
      chk <= 1'b0;
      if (rd_q != exp_q) begin
        if (!f_fail) begin
          fail_addr <= a_q;
          fail_exp  <= exp_q;
          fail_got  <= rd_q;
        end
        f_fail <= 1'b1;
        if (err_count != 16'hFFFF) err_count <= err_count + 16'd1;
      end
      if (fin) begin
        f_done <= 1'b1;
        runs   <= runs + 16'd1;
      end
    end
  end

  // ---- the pins -----------------------------------------------------------
  // Self-test when busy, otherwise the SNES window, wired as the GSU core
  // wires its save RAM: the address follows the bus, WE follows the CPU's
  // write strobe inside the CPU clock's high phase, and the SNES drives the
  // data only for a write to the window. OE is held off whenever the FPGA
  // drives the data, so the chip never fights it.
  wire snes_wr = win_hit & ~snes_write_n;
  wire run     = (st != S_IDLE);

  // The SD DMA first: it has no backpressure, so it cannot wait. It drives
  // the data for its whole block with OE off, so the chip never drives back.
  assign ram_addr  = sd_active ? sd_addr : run ? a19 : {r_page, addr_q[12:0]};
  assign ram_dout  = sd_active ? sd_data : run ? pat : din;
  assign ram_drive = sd_active ? 1'b1    : run ? (st == S_WRITE) : snes_wr;
  assign ram_we_n  = sd_active ? sd_we_n
                   : run ? ~((st == S_WRITE) & (c != 4'd0) & ~last)
                         : ~(win_hit & snes_cpu_clk & ~snes_write_n);
  assign ram_oe_n  = ram_drive;

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (sd_page) begin
      case (addr_q[3:0])
        4'h0: dout = sd_bytes[7:0];
        4'h1: dout = sd_bytes[15:8];
        4'h2: dout = sd_bytes[23:16];
        4'h3: dout = sd_blocks;
        4'h4: dout = sd_last[7:0];
        4'h5: dout = sd_last[15:8];
        4'h6: dout = {5'd0, sd_last[18:16]};
        default: dout = 8'h00;
      endcase
    end else
    case (addr_q[3:0])
      4'h0: dout = {5'd0, f_done, f_fail, busy};
      4'h1: dout = {4'd0, r_mode};
      4'h2: dout = {4'd0, r_len};
      4'h3: dout = {2'd0, r_page};
      4'h4: dout = fail_addr[7:0];
      4'h5: dout = fail_addr[15:8];
      4'h6: dout = {5'd0, fail_addr[18:16]};
      4'h7: dout = fail_exp;
      4'h8: dout = fail_got;
      4'h9: dout = err_count[7:0];
      4'hA: dout = err_count[15:8];
      4'hB: dout = r_seed[7:0];
      4'hC: dout = r_seed[15:8];
      4'hD: dout = {4'd0, start_req, 1'b0, st};
      4'hE: dout = runs[7:0];
      default: dout = runs[15:8];
    endcase
  end

endmodule
