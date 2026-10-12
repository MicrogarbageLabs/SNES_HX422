`timescale 1 ns / 1 ns
// ============================================================
//  hx_stage.v — HX-422 staging copier (F1), the lean successor of the
//  T5 copy engine.
//
//  One job only: copy a fixed 8,704-byte block from PSRAM into a block-RAM
//  window that the SNES DMAs from. It feeds the FMV player one vblank's
//  part at a time from a PSRAM ring: the 65816 writes the next part's
//  source address right after its DMA has used the window, and the copy is
//  long finished (~0.5 ms) before the next vblank needs it.
//
//    $30:6000-7FFF  window bytes 0-8191      (and the A22 mirror, $B0)
//    $31:6000-61FF  window bytes 8192-8703   (and $B1)
//      A DMA can't cross a bank, so a part is laid out as 8,192 bytes
//      for one channel's run plus up to 512 bytes for the others.
//
//    $3C10-$3C12  R/W  source byte address in PSRAM, low/mid/high; bit 0
//                      is ignored (PSRAM is read a word at a time).
//                      Writing $3C12 starts the copy. A start while busy
//                      is ignored; $3C10/$3C11 may be loaded at any time.
//    $3C13        R    bit 0 = busy
//    $3C14        R    retries: accesses the SD DMA interrupted (wraps).
//                      Bring-up only: non-zero proves a copy overlapped an
//                      SD read and survived it.
//
//  What it does not do, against T5: no scratch, no fill, no destination
//  or length, no other spaces, and NO PSRAM WRITES, so it can never touch
//  game code. The SNES side of the window is read-only.
//
//  Like the T5 engine it takes the PSRAM bus for each access (main.v gives
//  it any cycle the MCU isn't using), so the 65816 must be off PSRAM while
//  it runs -- the FMV player runs from WRAM. It yields to the SD DMA, which
//  seizes the whole bus, and repeats the access the DMA interrupted.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stage #(
  parameter [3:0]  CYCLE_LEN = 4'd7,
  parameter [12:0] WORDS     = 13'd4352     // 8,704 bytes
) (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,       // decode timing
  input      [16:0] addr_lo,      // SNES_ADDR[16:0]: block-RAM addressing
  input             wr_end,
  input       [7:0] din,
  output            stage_hit,
  output            reg_hit,
  output reg  [7:0] dout,

  // ---- PSRAM ----
  input             slot,         // main.v: no MCU access running or pending
  input             blocked,      // the SD DMA has seized the bus
  output reg        active,       // drive the PSRAM address from psram_addr
  output     [23:0] psram_addr,   // byte address, bit 0 always 0
  input      [15:0] rom_data_in,  // [15:8] the even byte, [7:0] the odd one
  output            busy
);

  // ---- decode ----------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  wire win0 = sysbank & (addr_q[21:16] == 6'h30) & (addr_q[15:13] == 3'b011);
  wire win1 = sysbank & (addr_q[21:16] == 6'h31) & (addr_q[15:9]  == 7'b0110000);
  assign stage_hit = win0 | win1;
  assign reg_hit   = sysbank & (addr_q[15:4] == 12'h3C1);

  // ---- registers ---------------------------------------------------------------
  reg  [7:0] r_lo = 8'd0, r_mid = 8'd0, r_hi = 8'd0;
  reg [22:0] cur = 23'd0;               // PSRAM word address
  reg [12:0] cnt = 13'd0;               // window word being filled
  reg        busy_r = 1'b0;
  reg  [3:0] delay = 4'd0;
  reg  [7:0] retries = 8'd0;
  assign busy       = busy_r;
  assign psram_addr = {cur, 1'b0};

  initial active = 1'b0;

  // ---- the window: one RAM of 16-bit words ----------------------------------
  // The engine writes a whole PSRAM word at once: [15:8] the even byte,
  // [7:0] the odd one. The SNES reads word {bank bit, A12-A1}, then A0 picks
  // the byte. One always block per port, so it infers a simple dual-port
  // block RAM. 4,352 words isn't a power of two, and left alone Quartus
  // slices it a bit per M9K (16 of them); 512-deep blocks need 9.
  (* max_depth = 512 *) reg [15:0] win [0:WORDS-1];
  reg        we_e = 1'b0;
  reg [12:0] wa_e = 13'd0;
  reg [15:0] wd_e = 16'd0;
  wire [12:0] wa_s = {addr_lo[16], addr_lo[12:1]};
  reg [15:0] win_q;

  always @(posedge clk) if (we_e) win[wa_e] <= wd_e;
  always @(posedge clk) win_q <= win[wa_s];

  // ---- register writes and the copy ----------------------------------------
  wire reg_wr = wr_end & reg_hit;

  always @(posedge clk) begin
    we_e <= 1'b0;

    if (reg_wr) begin
      case (addr_q[3:0])
        4'h0: r_lo  <= din;
        4'h1: r_mid <= din;
        4'h2: begin
                r_hi <= din;
                if (~busy_r) begin
                  cur    <= {din, r_mid, r_lo[7:1]};
                  cnt    <= 13'd0;
                  busy_r <= 1'b1;
                end
              end
        default: ;
      endcase
    end

    if (busy_r) begin
      if (~active) begin
        if (slot & ~blocked) begin
          active <= 1'b1;
          delay  <= CYCLE_LEN;
        end
      end else if (blocked) begin
        // The SD DMA took the bus mid-access: drop it and read it again.
        // A read has no side effects, so the retry is always safe.
        active  <= 1'b0;
        retries <= retries + 8'd1;
      end else if (delay == 4'd0) begin
        active <= 1'b0;
        we_e   <= 1'b1;
        wa_e   <= cnt;
        wd_e   <= rom_data_in;
        cur    <= cur + 23'd1;
        cnt    <= cnt + 13'd1;
        if (cnt == WORDS - 13'd1) busy_r <= 1'b0;
      end else begin
        delay <= delay - 4'd1;
      end
    end
  end

  // ---- read data -----------------------------------------------------------
  always @* begin
    if (reg_hit) begin
      case (addr_q[3:0])
        4'h0: dout = r_lo;
        4'h1: dout = r_mid;
        4'h2: dout = r_hi;
        4'h3: dout = {7'd0, busy_r};
        4'h4: dout = retries;
        default: dout = 8'h00;
      endcase
    end else begin
      dout = addr_lo[0] ? win_q[7:0] : win_q[15:8];
    end
  end

endmodule
