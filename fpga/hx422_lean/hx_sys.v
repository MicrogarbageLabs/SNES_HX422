`timescale 1 ns / 1 ns
// ============================================================
//  hx_sys.v — HX-422 system block (T4): the vector + ISR block, the
//  armed vector intercept, and the microsecond tick counter.
//
//  Everything here is fabric, never PSRAM, so it keeps working while the
//  SD DMA or an engine owns the PSRAM bus during a release.
//
//  ISR block, $3000-$33FF in banks with A22 = 0 ($00-$3F, $80-$BF):
//    1 KB of block RAM the 65816 reads, writes and executes. It sits in
//    the 3.58 MHz region. The game copies its vblank handler here at init.
//    The top 32 bytes, $33E0-$33FF, are the vector table.
//
//  Vector intercept: while ARMED, CPU reads of $00:FFE0-$00:FFFF come from
//    that table instead of PSRAM 0x00FFE0 — the native COP/BRK/ABORT/NMI/
//    IRQ vectors and the emulation-mode ones — except RESET ($FFFC-$FFFD),
//    which always comes from the ROM. The table offset is the address's
//    low 5 bits, so $00:FFEA reads $33EA.
//
//  ARMED is set by the game once the table holds valid vectors, and is
//    cleared when the CPU fetches the RESET vector (so every reset, however
//    it happens, boots from the ROM's own vectors with the intercept off)
//    and when the SNES has no clock. HX-421's full-table intercept had no
//    such bit and crashed by serving vectors before they were valid.
//
//  Registers, $3C00-$3C0F in banks with A22 = 0:
//    $3C00     R/W  bit 0 = ARMED
//    $3C01     R    bit 0 = a reset (RESET fetch or lost clock) disarmed
//                   the intercept since it was last armed. Cleared by
//                   arming. Lets a test see that a reset disarmed it.
//    $3C02     R/W  bit 0 = YIELD: the 65816 states that it is not using
//                   PSRAM, so an engine may own it. The release stub sets
//                   it once it is parked in WRAM, and the vblank handler
//                   sets it for as long as it runs from the ISR block
//                   above, which is fabric. It is what lets the audio
//                   queue filler work on a frame a lagging game never
//                   released on. Cleared whenever a reset disarms.
//                   Software's promise, not something the core can check:
//                   a PSRAM read taken while it is set reads an engine's
//                   access instead.
//    $3C03     R    bit 0 = the core currently thinks the SNES clock is
//                   dead, bit 1 = the reset stretch is active. Both of
//                   those conditions IGNORE a write to ARMED or YIELD,
//                   because the disarm branch takes priority, so a stuck
//                   one silently disables the handler and the audio
//                   refill window together.
//    $3C08-0F  R    tick counter, microseconds, 64 bit little-endian.
//                   Reading $3C08 latches all eight bytes, so read the low
//                   byte first and the rest come from the same instant.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_sys (
  input             clk,          // CLK2, 96 MHz
  input      [23:0] addr_q,       // decoded SNES address (stock timing)
  input       [9:0] addr_ram,     // SNES_ADDR[9:0], the BRAM address
  input             rd_start,     // SNES read strobe falling edge
  input             wr_end,       // SNES write strobe rising edge
  input       [7:0] din,          // SNES data bus (for writes)
  input             snes_dead,    // no SNES clock
  output            sys_hit,      // $3000-$33FF or $3C00-$3C0F: drive/accept the bus
  output            vec_hit,      // an intercepted vector read (/ROMSEL low)
  output reg  [7:0] dout,         // read data for sys_hit | vec_hit
  output            armed_o,
  output            yield_o,      // the 65816 is not using PSRAM (T8)
  output            reset_o,      // a reset just happened, by either route
  input      [15:0] clk_edges,    // bring-up: SNES CPU clock edges counted
  input      [15:0] dead_events   // bring-up: times the core called it dead
);

  // ---- decode ----------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  wire isr_hit = sysbank & (addr_q[15:10] == 6'b001100);          // $3000-$33FF
  wire reg_hit = sysbank & (addr_q[15:4]  == 12'h3C0);            // $3C00-$3C0F
  wire vec_rng = (addr_q[23:5] == 19'h007FF);                     // $00:FFE0-FFFF
  wire vec_rst = (addr_q[4:1] == 4'b1110);                        // $FFFC-$FFFD

  reg armed = 1'b0;
  reg armed_at_reset = 1'b0;
  reg yield = 1'b0;

  assign sys_hit = isr_hit | reg_hit;
  assign vec_hit = armed & vec_rng & ~vec_rst;
  assign armed_o = armed;
  assign yield_o = yield;

  // The same condition the disarm below uses, published so other blocks can
  // reset with the console. The dead-clock half alone is not enough: whether
  // a console reset holds the CPU clock low for the full millisecond depends
  // on the console, but the RESET vector fetch happens every single time.
  // Stretched a few cycles so a one-cycle pulse cannot be missed.
  reg reset_cond_d = 1'b1;
  wire reset_cond  = snes_dead | (rd_start & (addr_q == 24'h00FFFC));
  wire reset_ev    = reset_cond & ~reset_cond_d;

  reg [3:0] reset_hold = 0;
  always @(posedge clk)
    if (reset_ev)             reset_hold <= 4'hF;
    else if (reset_hold != 0) reset_hold <= reset_hold - 4'd1;
  assign reset_o = (reset_hold != 0);

  // ---- ISR block RAM (inferred M9K; one read port shared with writes) -------
  // $FFE0-$FFFF has the same low 10 bits as $33E0-$33FF, so vector reads
  // need no address mux.
  reg [7:0] ram [0:1023];
  reg [7:0] ram_q;
  always @(posedge clk) begin
    if (wr_end & isr_hit) ram[addr_ram] <= din;
    ram_q <= ram[addr_ram];
  end

  // ---- ARMED ----------------------------------------------------------------
  // A console reset usually trips both disarm paths: the firmware holds the
  // CPU in reset long enough for its clock to count as dead, then the CPU
  // fetches RESET. So armed_at_reset records "armed, then disarmed by either",
  // sticky until the game arms again (hx_init reads it before arming).
  //  Disarm on the EVENT, not on the condition. Written as a level test --
  //  which is how this started -- the branch sits in front of the register
  //  writes, so for as long as the core believes the clock is dead it
  //  silently swallows every write to ARMED and YIELD. That disables the
  //  vblank handler and the audio refill window together, with nothing to
  //  show for it: on the cart, pads that never read and sound that never
  //  played, for days. A reset is an event; treat it as one, and let a
  //  write always land.
  always @(posedge clk) begin
    reset_cond_d <= reset_cond;

    if (reset_ev) begin
      if (armed) armed_at_reset <= 1'b1;
      armed <= 1'b0;
      yield <= 1'b0;                     // a reset revokes the promise too
    end

    // The write comes after, so a write in the same cycle as a reset wins
    // for that register: software's last word is never lost.
    if (wr_end & reg_hit & (addr_q[3:0] == 4'h0)) begin
      armed <= din[0];
      if (din[0]) armed_at_reset <= 1'b0;
    end
    if (wr_end & reg_hit & (addr_q[3:0] == 4'h2)) begin
      yield <= din[0];
    end
  end

  // ---- tick counter: 96 MHz / 96 = 1 us ---------------------------------------
  reg  [6:0]  presc = 7'd0;
  reg  [63:0] ticks = 64'd0;
  reg  [63:0] snap  = 64'd0;
  always @(posedge clk) begin
    if (presc == 7'd95) begin
      presc <= 7'd0;
      ticks <= ticks + 64'd1;
    end else begin
      presc <= presc + 7'd1;
    end
    if (rd_start & reg_hit & (addr_q[3:0] == 4'h8)) snap <= ticks;
  end

  // ---- read data ----------------------------------------------------------------
  always @* begin
    if (reg_hit) begin
      case (addr_q[3:0])
        4'h0:    dout = {7'd0, armed};
        4'h1:    dout = {7'd0, armed_at_reset};
        4'h2:    dout = {7'd0, yield};
        4'h3:    dout = {6'd0, (reset_hold != 0), snes_dead};
        4'h4:    dout = clk_edges[7:0];
        4'h5:    dout = clk_edges[15:8];
        4'h6:    dout = dead_events[7:0];
        4'h7:    dout = dead_events[15:8];
        4'h8:    dout = snap[7:0];
        4'h9:    dout = snap[15:8];
        4'hA:    dout = snap[23:16];
        4'hB:    dout = snap[31:24];
        4'hC:    dout = snap[39:32];
        4'hD:    dout = snap[47:40];
        4'hE:    dout = snap[55:48];
        4'hF:    dout = snap[63:56];
        default: dout = 8'h00;
      endcase
    end else begin
      dout = ram_q;
    end
  end

endmodule
