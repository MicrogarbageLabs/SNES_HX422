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
//    the mixer        (G2) sample reads, and from rev 0.49 its effects'
//                     delay-line reads and writes (mx_we).
//    the mover        (rev 0.38) hx_mover WRITING bytes it read from PSRAM
//                     (the copier's old slot, revs 0.32-0.36), when nothing
//                     above wants the bus.
//    the stream port  (rev 0.36) hx_fstream filling its FIFO from the
//                     two-layer FMV ring, when nothing above wants the bus.
//    the actor engine (T14, rev 0.34) hx_ae_if's descriptor and mask reads,
//                     when nothing above wants the bus.
//    the self-test    (G0) bring-up: walks the chip at a chosen access length.
//
//  Arbitration: the FIFO goes first when it holds two or more bytes, the
//  mixer next, then a lone FIFO byte, then the mover, then the stream
//  port, then the actor engine, then the self-test.
//  A mixer read takes L+1 clocks, in which at most one SD byte can arrive,
//  so the FIFO never passes three entries; an overflow is counted anyway.
//
//  The 65816 never sees this bus (rev 0.27): no window, no mapping. Games
//  refer to second-bus addresses only as numbers in commands to the ARM
//  (LOAD2, SOPEN) and in mixer voice words. To check what is in it, a
//  CHECKSUM engine -- a fourth, lowest-priority client -- sums any range,
//  and the ARM sums the same range of the source file (firmware op 15).
//  A one-byte checksum is the byte itself, so a ROM can bisect a mismatch
//  down to the first bad byte and both its values.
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
//    +3  R bit 0: the bring-up tools are built (was the window page)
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
//           mixer requesting, bit 5 the self-test, bit 6 the checksum running,
//           bit 7 the mover requesting
//
//  Checksum, $3CB0-$3CBF (Fletcher-16x2: s1 += byte, s2 += s1, both mod
//  65,536, from 0; firmware op 15 computes the same over a file):
//    +0..2  R/W start address    +3..5  R/W length in bytes
//    +6     W bit 0 = start; R bit 0 = running
//    +8..9  R s1                 +A..B  R s2
//
//  BRINGUP = 0 (rev 0.54, the shipping default; build-fpga -BringUp sets 1)
//  builds none of the bring-up tools: the self-test, the SD instruments and
//  the checksum. Their registers read 0, except the access length (+2,
//  which games set) and +3 bit 0, which reads 1 when they are built.
//  With them gone a checksum reads s1 = s2 = 0 at once, so two sums always
//  agree: a ROM that compares sums should check that bit first.
//
//  One access of length L, in clocks from the address going out:
//    write  data driven all L; WE low for clocks 1..L-2
//    read   OE low, sampled on the edge that ends clock L-1
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_sram2 #(
  parameter BRINGUP = 1,         // 0: no self-test, SD instruments or checksum (rev 0.54)
  parameter AW = 19              // address bits the self-test walks; benches shrink it
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input             wr_end,
  input       [7:0] din,          // SNES_DATA (register writes only)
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

  // ---- the mixer: hold req until ack; ack is one clock, with the byte. A
  //      write (rev 0.49) takes its byte at the grant, like the mover's ----
  input             mx_req,
  input      [18:0] mx_addr,
  input             mx_we,
  input       [7:0] mx_wdata,
  output reg        mx_ack = 1'b0,
  output reg  [7:0] mx_rdata = 8'd0,

  // ---- the mover (rev 0.38): a WRITE client, the same handshake; the byte
  //      is taken at the grant, so hold it with req until the ack ----
  input             mv_req,
  input      [18:0] mv_addr,
  input       [7:0] mv_data,
  output reg        mv_ack = 1'b0,

  // ---- the FMV stream port (rev 0.36): the same handshake ----
  input             fs_req,
  input      [18:0] fs_addr,
  output reg        fs_ack = 1'b0,
  output reg  [7:0] fs_rdata = 8'd0,

  // ---- the actor engine (T14, rev 0.34): the same handshake ----
  input             ae_req,
  input      [18:0] ae_addr,
  input             ae_we,        // the 3D core (HX_CORE3D) writes its frame records through this port;
  input       [7:0] ae_wdata,     // the actor engine only reads (tied 0). The byte is taken at the grant
  output reg        ae_ack = 1'b0,
  output reg  [7:0] ae_rdata = 8'd0,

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
  assign reg_hit = sysbank & ((addr_q[15:4] == 12'h3C7) | (addr_q[15:4] == 12'h3C8)
                            | (addr_q[15:4] == 12'h3CB));
  wire   pg7     = (addr_q[7:4] == 4'h7);                          // self-test
  wire   sd_page = (addr_q[7:4] == 4'h8);                          // SD instruments
  wire   pgB     = (addr_q[7:4] == 4'hB);                          // checksum
  wire   reg_wr  = wr_end & reg_hit;

  reg  [3:0] r_len  = 4'd7;

  // ---- the access machine --------------------------------------------------
  localparam C_SD = 3'd0, C_MX = 3'd1, C_BI = 3'd2, C_CK = 3'd3, C_MV = 3'd4, C_AE = 3'd5, C_FS = 3'd6;
  reg        x_busy = 1'b0;
  reg  [2:0] x_who;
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
  wire       sd_push = sd_byte | mw_we;
  wire [26:0] push_word = sd_byte ? {sd_addr, sd_data} : {mw_addr, mw_data};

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

  wire bi_req = (BRINGUP != 0) & (st != S_IDLE) & ~bi_ack;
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

  // ---- the checksum, the lowest-priority client ----------------------------
  reg [18:0] ck_addr = 19'd0, ck_a = 19'd0;
  reg [23:0] ck_len = 24'd0, ck_left = 24'd0;
  reg [15:0] ck_s1 = 16'd0, ck_s2 = 16'd0;
  reg        ck_run = 1'b0, ck_ack = 1'b0, ck_go = 1'b0;
  reg  [7:0] ck_rdata;
  wire       ck_req = (BRINGUP != 0) & ck_run & ~ck_ack;
  wire [15:0] ck_s1n = ck_s1 + {8'd0, ck_rdata};
  always @(posedge clk) begin
    if (reg_wr & pgB & (BRINGUP != 0)) begin
      case (addr_q[3:0])
        4'h0: ck_addr[7:0]   <= din;
        4'h1: ck_addr[15:8]  <= din;
        4'h2: ck_addr[18:16] <= din[2:0];
        4'h3: ck_len[7:0]    <= din;
        4'h4: ck_len[15:8]   <= din;
        4'h5: ck_len[23:16]  <= din;
        4'h6: ck_go          <= din[0];
        default: ;
      endcase
    end
    if (ck_go & ~ck_run) begin
      ck_go   <= 1'b0;
      ck_s1   <= 16'd0;
      ck_s2   <= 16'd0;
      ck_a    <= ck_addr;
      ck_left <= ck_len;
      ck_run  <= (ck_len != 24'd0);
    end else if (ck_run & ck_ack) begin
      ck_s1   <= ck_s1n;
      ck_s2   <= ck_s2 + ck_s1n;
      ck_a    <= ck_a + 19'd1;
      ck_left <= ck_left - 24'd1;
      if (ck_left == 24'd1) ck_run <= 1'b0;
    end
  end

  // ---- arbitration ---------------------------------------------------------
  wire mx_want = mx_req & ~mx_ack;
  wire mv_want = mv_req & ~mv_ack;
  wire fs_want = fs_req & ~fs_ack;
  wire ae_want = ae_req & ~ae_ack;
  wire g_sd = ~x_busy & ((f_cnt >= 3'd2) | ((f_cnt != 3'd0) & ~mx_want));
  wire g_mx = ~x_busy & ~g_sd & mx_want;
  wire g_mv = ~x_busy & ~g_sd & ~g_mx & mv_want;
  wire g_fs = ~x_busy & ~g_sd & ~g_mx & ~mv_want & fs_want;
  wire g_ae = ~x_busy & ~g_sd & ~g_mx & ~mv_want & ~fs_want & ae_want;
  wire g_bi = ~x_busy & ~g_sd & ~g_mx & ~mv_want & ~fs_want & ~ae_want & bi_req;
  wire g_ck = ~x_busy & ~g_sd & ~g_mx & ~mv_want & ~fs_want & ~ae_want & ~bi_req & ck_req;

  // ---- SD instruments ------------------------------------------------------
  reg [23:0] sd_bytes = 24'd0;
  reg  [7:0] sd_blocks = 8'd0;
  reg [18:0] sd_last = 19'd0;
  wire clr_sd = reg_wr & sd_page & (addr_q[3:0] == 4'h0);

  always @(posedge clk) begin
    sd_we_q  <= sd_we_n;
    sd_act_q <= sd_active;
    mx_ack   <= 1'b0;
    mv_ack   <= 1'b0;
    fs_ack   <= 1'b0;
    ae_ack   <= 1'b0;
    bi_ack   <= 1'b0;
    ck_ack   <= 1'b0;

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
    end else begin
      if (sd_push) begin
        sd_bytes <= sd_bytes + 24'd1;
        sd_last  <= push_word[26:8];
      end
      if (sd_active & ~sd_act_q) sd_blocks <= sd_blocks + 8'd1;
    end

    // one access at a time
    if (g_sd | g_mx | g_mv | g_fs | g_ae | g_bi | g_ck) begin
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
        x_we   <= mx_we;
        x_addr <= mx_addr;
        x_data <= mx_wdata;
      end else if (g_mv) begin
        x_who  <= C_MV;
        x_we   <= 1'b1;
        x_addr <= mv_addr;
        x_data <= mv_data;
      end else if (g_fs) begin
        x_who  <= C_FS;
        x_we   <= 1'b0;
        x_addr <= fs_addr;
      end else if (g_ae) begin
        x_who  <= C_AE;
        x_we   <= ae_we;
        x_addr <= ae_addr;
        x_data <= ae_wdata;
      end else if (g_bi) begin
        x_who  <= C_BI;
        x_we   <= (st == S_WRITE);
        x_addr <= a19;
        x_data <= pat;
      end else begin
        x_who  <= C_CK;
        x_we   <= 1'b0;
        x_addr <= ck_a;
      end
    end else if (x_busy) begin
      c <= c + 4'd1;
      we_n_r <= ~(x_we & (c < r_len - 4'd2));   // low for clocks 1..L-2
      if (last) begin
        x_busy <= 1'b0;
        c      <= 4'd0;
        we_n_r <= 1'b1;
        if (x_who == C_MX) begin mx_ack <= 1'b1; mx_rdata <= ram_din; end
        if (x_who == C_MV) mv_ack <= 1'b1;
        if (x_who == C_FS) begin fs_ack <= 1'b1; fs_rdata <= ram_din; end
        if (x_who == C_AE) begin ae_ack <= 1'b1; ae_rdata <= ram_din; end
        if (x_who == C_BI) begin bi_ack <= 1'b1; bi_rdata <= ram_din; end
        if (x_who == C_CK) begin ck_ack <= 1'b1; ck_rdata <= ram_din; end
      end
    end
  end

  // ---- the self-test: registers and walk ------------------------------------
  always @(posedge clk) begin
    if (reg_wr & pg7) begin
      case (addr_q[3:0])
        4'h0: if (din[0] && BRINGUP != 0) start_req <= 1'b1;
        4'h1: r_mode <= din[3:0];
        4'h2: r_len  <= (din[3:0] < 4'd3) ? 4'd3 : din[3:0];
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
  // Only the access machine drives them. OE is on only for its reads; WE is
  // only ever its registered strobe; idle, nothing drives and nothing is
  // enabled.
  assign ram_addr  = x_addr;
  assign ram_dout  = x_data;
  assign ram_drive = x_busy & x_we;
  assign ram_we_n  = x_busy ? we_n_r : 1'b1;
  assign ram_oe_n  = ~(x_busy & ~x_we);

  // ---- register reads ---------------------------------------------------
  always @* begin
    if (BRINGUP == 0) begin
      // only the access length and the build bit
      dout = (~sd_page & ~pgB & (addr_q[3:0] == 4'h2)) ? {4'd0, r_len} : 8'h00;
    end else if (sd_page) begin
      case (addr_q[3:0])
        4'h0: dout = sd_bytes[7:0];
        4'h1: dout = sd_bytes[15:8];
        4'h2: dout = sd_bytes[23:16];
        4'h3: dout = sd_blocks;
        4'h4: dout = sd_last[7:0];
        4'h5: dout = sd_last[15:8];
        4'h6: dout = {5'd0, sd_last[18:16]};
        4'h7: dout = {f_ovf, 4'd0, f_max};
        4'h8: dout = {mv_req, ck_run, busy, mx_req, f_cnt, x_busy};
        default: dout = 8'h00;
      endcase
    end else if (pgB) begin
      case (addr_q[3:0])
        4'h0: dout = ck_addr[7:0];
        4'h1: dout = ck_addr[15:8];
        4'h2: dout = {5'd0, ck_addr[18:16]};
        4'h3: dout = ck_len[7:0];
        4'h4: dout = ck_len[15:8];
        4'h5: dout = ck_len[23:16];
        4'h6: dout = {7'd0, ck_run | ck_go};
        4'h8: dout = ck_s1[7:0];
        4'h9: dout = ck_s1[15:8];
        4'hA: dout = ck_s2[7:0];
        4'hB: dout = ck_s2[15:8];
        default: dout = 8'h00;
      endcase
    end else
    case (addr_q[3:0])
      4'h0: dout = {5'd0, f_done, f_fail, busy};
      4'h1: dout = {4'd0, r_mode};
      4'h2: dout = {4'd0, r_len};
      4'h3: dout = 8'h01;                // the bring-up tools are built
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
