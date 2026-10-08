`timescale 1 ns / 1 ns
// ============================================================
//  hx_sram2.v -- the cart's second memory bus: a 512 KB, 8-bit, 45 ns SRAM
//  that both MK2 and MK3 carry and the base core never drives.
//
//  One access machine owns the pins, with the timing G0 measured (clean at
//  4 clocks, run at 5). Three clients share it, in this order:
//
//    SD DMA target 3  (G1) the ARM's offloaded file reads (LOAD2). The stock
//                     SD engine cannot wait, so each byte is caught when its
//                     write strobe ends and queued in a 4-entry FIFO.
//    MCU writes       (G3) SPI $CC bursts from mcu_cmd.v: the ARM's own
//                     buffered stream reads. Same FIFO; a byte at most every
//                     ~18 clocks. The ARM never does both at once. A byte
//                     arrives every 8 clocks and a write takes L+1, so the
//                     mixer still gets reads in between instead of losing
//                     the bus for a whole 512-byte block (43 us -- longer than
//                     two mixer frames).
//    the mixer        (G2) sample reads.
//    the self-test    (G0) bring-up: walks the chip at a chosen access length.
//
//  Arbitration: the FIFO goes first when it holds two or more bytes, the
//  mixer next, then a lone FIFO byte, then the self-test. A mixer read takes
//  L+1 clocks, in which at most one SD byte can arrive, so the FIFO never
//  passes three entries; an overflow is counted anyway.
//
//  $3F:6000-7FFF  an 8 KB SNES window (and its A22 mirror, $BF), page
//                 register $3C73, SRAM2 address = {page[5:0], A[12:0]}.
//                 WRITES are latched as the CPU's write ends and queued in the
//                 same FIFO as the SD and SPI bytes, so they never touch the
//                 pins directly and cannot collide with anything. (Rev 0.22-
//                 0.24 drove them straight to the pins, gated on the bus being
//                 idle; on the cart they stopped landing even on a fresh FPGA
//                 with nothing running.) READS are still wired straight to the
//                 pins while no access is in flight; a latched read client is
//                 G4's.
//
//  Registers, $3C70-$3C7F:
//    +0  W: command, bit 0 = start the self-test
//        R: status, bit 0 busy, bit 1 a mismatch since the last start,
//           bit 2 the last run finished
//    +1  R/W mode: bits 1:0 pattern (0 address hash, 1 LFSR, 2 checkerboard
//        $55/$AA, 3 walking one), bit 2 invert, bit 3 verify only (skip
//        the write pass: checks what something else wrote)
//    +2  R/W access length in clocks, 3..15, for EVERY client (reset 7, the
//        GSU core's; G0 measured 4 as the floor, so games set 5)
//    +3  R/W window page, 0..63
//    +4..6  R first failing address
//    +7  R expected byte there, +8 R the byte read
//    +9..A  R mismatch count, saturating at $FFFF
//    +B..C  R/W LFSR seed (0 is replaced by 1)
//    +D  R the self-test's state, for a hang
//    +E..F  R runs completed since configuration -- proves a run happened
//
//  SD DMA instruments, $3C80-$3C8F:
//    +0..2  R bytes written here by SD DMA or MCU bursts (W to +0: clear)
//    +3     R SD DMA blocks that targeted this bus
//    +4..6  R the address of the last byte written
//    +7     R bit 7 the FIFO has overflowed (sticky, cleared with +0),
//           bits 2:0 the deepest it has been
//    +8     R live: bit 0 an access in flight, bits 3:1 FIFO depth, bit 4 the
//           mixer requesting, bit 5 the self-test running
//    +9..A  R SNES window writes queued (cleared with +0)
//
//  One access of length L, in clocks from the address going out:
//    write  data driven all L; WE low for clocks 1..L-2
//    read   OE low, sampled on the edge that ends clock L-1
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

  // ---- MCU burst writes (SPI $CC), one byte per pulse ----
  input             mw_we,
  input      [18:0] mw_addr,
  input       [7:0] mw_data,

  // ---- the mixer: hold req until ack; ack is one clock, with the byte ----
  input             mx_req,
  input      [18:0] mx_addr,
  output reg        mx_ack = 1'b0,
  output reg  [7:0] mx_rdata = 8'd0,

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
  wire   reg_wr  = wr_end & reg_hit;

  reg  [3:0] r_len  = 4'd7;
  reg  [5:0] r_page = 6'd0;

  // ---- the access machine --------------------------------------------------
  localparam C_SD = 2'd0, C_MX = 2'd1, C_BI = 2'd2;
  reg        x_busy = 1'b0;
  reg  [1:0] x_who;
  reg        x_we;
  reg [18:0] x_addr;
  reg  [7:0] x_data;
  reg  [3:0] c = 4'd0;
  reg        we_n_r = 1'b1;       // WE from a register: a decode of c can glitch
  wire       last = (c == r_len - 4'd1);

  // ---- SD FIFO: a byte is caught as its write strobe ends -------------------
  reg [26:0] fifo [0:3];          // {addr, data}
  reg  [1:0] f_wp = 2'd0, f_rp = 2'd0;
  reg  [2:0] f_cnt = 3'd0, f_max = 3'd0;
  reg        f_ovf = 1'b0;
  reg        sd_we_q = 1'b1, sd_act_q = 1'b0;
  wire       sd_byte = sd_active & sd_we_n & ~sd_we_q;   // strobe just rose
  // a window write, latched as the CPU's write ends; it waits a clock if an
  // SD or SPI byte is being queued in the same one (they are ~27 clocks apart)
  reg        sw_pend = 1'b0;
  reg [26:0] sw_word = 27'd0;
  wire       sw_push = sw_pend & ~(sd_byte | mw_we);
  wire       sd_push = sd_byte | mw_we | sw_push;
  wire [26:0] push_word = sd_byte ? {sd_addr, sd_data}
                        : mw_we   ? {mw_addr, mw_data} : sw_word;

  // ---- the self-test, a client like any other ------------------------------
  localparam S_IDLE = 2'd0, S_WRITE = 2'd1, S_READ = 2'd2;
  reg  [3:0] r_mode = 4'd0;
  reg [15:0] r_seed = 16'h0001;
  reg  [1:0] st = S_IDLE;
  reg [AW-1:0] a;
  wire [18:0]  a19 = a;
  reg [15:0] lfsr;
  reg        start_req = 1'b0;
  reg        f_fail = 1'b0, f_done = 1'b0;
  reg [18:0] fail_addr = 19'd0;
  reg  [7:0] fail_exp = 8'd0, fail_got = 8'd0;
  reg [15:0] err_count = 16'd0;
  reg [15:0] runs = 16'd0;
  reg        bi_ack = 1'b0;
  reg  [7:0] bi_rdata;

  wire bi_req = (st != S_IDLE) & ~bi_ack;
  wire busy   = (st != S_IDLE);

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

  // ---- arbitration ---------------------------------------------------------
  wire mx_want = mx_req & ~mx_ack;
  wire g_sd = ~x_busy & ((f_cnt >= 3'd2) | ((f_cnt != 3'd0) & ~mx_want));
  wire g_mx = ~x_busy & ~g_sd & mx_want;
  wire g_bi = ~x_busy & ~g_sd & ~g_mx & bi_req;

  // ---- SD instruments ------------------------------------------------------
  reg [23:0] sd_bytes = 24'd0;
  reg [15:0] win_writes = 16'd0;
  reg  [7:0] sd_blocks = 8'd0;
  reg [18:0] sd_last = 19'd0;
  wire clr_sd = reg_wr & sd_page & (addr_q[3:0] == 4'h0);

  always @(posedge clk) begin
    sd_we_q  <= sd_we_n;
    sd_act_q <= sd_active;
    mx_ack   <= 1'b0;

    if (wr_end & win_hit) begin
      sw_pend <= 1'b1;
      sw_word <= {r_page, addr_q[12:0], din};
    end else if (sw_push) sw_pend <= 1'b0;
    bi_ack   <= 1'b0;

    // SD FIFO in and out, and the counters that watch it
    if (sd_push) begin
      fifo[f_wp] <= push_word;
      f_wp <= f_wp + 2'd1;
    end
    if (sd_push & ~g_sd) begin
      if (f_cnt == 3'd4) f_ovf <= 1'b1;
      else f_cnt <= f_cnt + 3'd1;
    end else if (g_sd & ~sd_push) f_cnt <= f_cnt - 3'd1;
    if (f_cnt > f_max) f_max <= f_cnt;

    if (clr_sd) begin
      sd_bytes  <= 24'd0;
      sd_blocks <= 8'd0;
      f_ovf     <= 1'b0;
      f_max     <= 3'd0;
      win_writes <= 16'd0;
    end else begin
      if (wr_end & win_hit) win_writes <= win_writes + 16'd1;
      if (sd_push) begin
        sd_bytes <= sd_bytes + 24'd1;
        sd_last  <= push_word[26:8];
      end
      if (sd_active & ~sd_act_q) sd_blocks <= sd_blocks + 8'd1;
    end

    // one access at a time
    if (g_sd | g_mx | g_bi) begin
      x_busy <= 1'b1;
      c      <= 4'd0;
      we_n_r <= 1'b1;                       // clock 0: address out, WE high
      if (g_sd) begin
        x_who  <= C_SD;
        x_we   <= 1'b1;
        {x_addr, x_data} <= fifo[f_rp];
        f_rp   <= f_rp + 2'd1;
      end else if (g_mx) begin
        x_who  <= C_MX;
        x_we   <= 1'b0;
        x_addr <= mx_addr;
      end else begin
        x_who  <= C_BI;
        x_we   <= (st == S_WRITE);
        x_addr <= a19;
        x_data <= pat;
      end
    end else if (x_busy) begin
      c <= c + 4'd1;
      we_n_r <= ~(x_we & (c < r_len - 4'd2));   // low for clocks 1..L-2
      if (last) begin
        x_busy <= 1'b0;
        c      <= 4'd0;
        we_n_r <= 1'b1;
        if (x_who == C_MX) begin mx_ack <= 1'b1; mx_rdata <= ram_din; end
        if (x_who == C_BI) begin bi_ack <= 1'b1; bi_rdata <= ram_din; end
      end
    end
  end

  // ---- the self-test: registers and walk ------------------------------------
  always @(posedge clk) begin
    if (reg_wr & ~sd_page) begin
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
        lfsr <= seed_ok;
        st   <= r_mode[3] ? S_READ : S_WRITE;
      end

      S_WRITE: if (bi_ack) begin
        a    <= a + 1'b1;
        lfsr <= lfsr_next;
        if (&a) begin                         // whole chip written: verify it
          st   <= S_READ;
          lfsr <= seed_ok;
        end
      end

      S_READ: if (bi_ack) begin
        if (bi_rdata != pat) begin
          if (!f_fail) begin
            fail_addr <= a19;
            fail_exp  <= pat;
            fail_got  <= bi_rdata;
          end
          f_fail <= 1'b1;
          if (err_count != 16'hFFFF) err_count <= err_count + 16'd1;
        end
        a    <= a + 1'b1;
        lfsr <= lfsr_next;
        if (&a) begin
          st     <= S_IDLE;
          f_done <= 1'b1;
          runs   <= runs + 16'd1;
        end
      end

      default: st <= S_IDLE;
    endcase
  end

  // ---- the pins -----------------------------------------------------------
  // The access machine when it runs -- every write, the window's included,
  // goes through it. Otherwise the pins show the window's address with OE
  // on, so a window READ sees the chip directly. WE is only ever the
  // machine's registered strobe.
  assign ram_addr  = x_busy ? x_addr : {r_page, addr_q[12:0]};
  assign ram_dout  = x_data;
  assign ram_drive = x_busy & x_we;
  assign ram_we_n  = x_busy ? we_n_r : 1'b1;
  assign ram_oe_n  = ram_drive;
  wire unused_ok = snes_write_n | snes_cpu_clk;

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
        4'h7: dout = {f_ovf, 4'd0, f_max};
        4'h8: dout = {2'd0, busy, mx_req, f_cnt, x_busy};
        4'h9: dout = win_writes[7:0];
        4'hA: dout = win_writes[15:8];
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
      4'hD: dout = {4'd0, start_req, x_busy, st};
      4'hE: dout = runs[7:0];
      default: dout = runs[15:8];
    endcase
  end

endmodule
