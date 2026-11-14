`timescale 1 ns / 1 ns
// ============================================================
//  HX-422 lean core (rev 0.2): the smallest core that still lets the stock
//  firmware load and run a game.
//
//  Kept from stock sd2snes_base, with the same timing: SNES bus
//  synchronisers, the MCU SPI command interface (spi + mcu_cmd; everything
//  mcu_cmd decodes that nothing here consumes is pruned by synthesis), SD DMA
//  for ROM loading, the slot state machine for MCU PSRAM access, and the
//  $2A00-$2FFF snescmd BRAM. The firmware needs snescmd: after programming a
//  core, load_rom() waits for the menu (spinning in WRAM) to post
//  SNES_CMD_RESET there.
//
//  Removed: every mapper, SRAM/save handling, BS-X, cheats, CTX, the DMA
//  core, MSU-1 + DAC, RTC/S-RTC, the $213F/$2100 patches, the spin loop,
//  and B-bus snooping.
//
//  Fixed memory map (SNES address A -> PSRAM byte address P):
//      $C0-$FF:0000-FFFF             P = A[21:0]              0x000000-0x3FFFFF
//      $40-$7D:0000-FFFF             P = 0x400000 | A[21:0]   0x400000-0x7DFFFF
//      $00-$3F,$80-$BF:8000-FFFF     P = A[21:0]  (HiROM mirror of $C0-$FF)
//  i.e. P = {0, ~A23 & A22, A[21:0]}, selected by /ROMSEL alone, but for
//  $E0-$FF, where bits 21-23 come from the window register (hx_win.v). PSRAM
//  0x7E0000-0x7FFFFF sits behind the WRAM banks and is unreachable, as on
//  any ExHiROM cart. Reset vectors and the header come from PSRAM 0x00FFxx,
//  so ROM images use the HiROM layout.
//
//  Writes: allowed for P >= 0x080000. The low 512 KB is the code region and
//  read-only from the SNES (the MCU can still load it).
//
//  Bus 2 (lean-audio): the 512 KB 8-bit SRAM, through hx_sram2.v. The 65816
//  never sees it (rev 0.27 removed the window); the SD DMA, the ARM's SPI
//  bursts, the mixer, the PSRAM mover (rev 0.38), the FMV stream port
//  (rev 0.36), the actor engine (rev 0.34), a self-test and a checksum
//  engine share it. Stock left these pins undriven.
//
//  Signature: $2800-$2807 (banks $00-$3F/$80-$BF) read
//      'H' 'X' '4' '2' '2' <rev major> <rev minor> $A5
//  from the fabric. It sits outside PSRAM, so it stays readable while
//  something else owns the PSRAM bus.
// ============================================================
`include "config.vh"

module main(
  input SNES_CIC_CLK,
  /* Bus 1: 2x PSRAM, 64Mbit, 16bit, 70ns */
  output [21:0] ROM_ADDR,
  output ROM_1CE,
  output ROM_2CE,
  output ROM_ZZ,
  /* debug */
  output PM6_out,
  output PN6_out,
  input  PT5_in,

  input CLKIN,

  /* SNES signals */
  input [23:0] SNES_ADDR_IN,
  input SNES_READ_IN,
  input SNES_WRITE_IN,
  input SNES_ROMSEL_IN,
  inout [7:0] SNES_DATA,
  input SNES_CPU_CLK_IN,
  input SNES_REFRESH,
  output SNES_IRQ,
  output SNES_DATABUS_OE,
  output SNES_DATABUS_DIR,
  input SNES_SYSCLK,

  input [7:0] SNES_PA_IN,
  input SNES_PARD_IN,
  input SNES_PAWR_IN,

  /* PSRAM data/control */
  inout [15:0] ROM_DATA,
  output ROM_OE,
  output ROM_WE,
  output ROM_BHE,
  output ROM_BLE,

  /* Bus 2: SRAM, 4 Mbit, 8 bit, 45 ns (hx_sram2.v) */
  inout [7:0] RAM_DATA,
  output [18:0] RAM_ADDR,
  output RAM_OE,
  output RAM_WE,

  /* MCU signals */
  input SPI_MOSI,
  inout SPI_MISO,
  input SPI_SS,
  input SPI_SCK,

  output MCU_RDY,

  output DAC_MCLK,
  output DAC_LRCK,
  output DAC_SDOUT,

  /* SD signals */
  input [3:0] SD_DAT,
  inout SD_CMD,
  inout SD_CLK
);

localparam [7:0] HX422_REV_MAJOR = 8'd0;
localparam [7:0] HX422_REV_MINOR = 8'd60;   // 0.9 cycle stealing (failed on hardware); 0.10 release-gated + SD DMA retry
                                            // 0.20 lean-audio line (branched at 0.10): Bus 2 window + self-test (G0)
                                            // 0.21 SD DMA target 3 -> Bus 2 (G1)
                                            // 0.22 serial mixer + lean DAC; Bus 2 shared by SD, mixer, self-test (G2)
                                            // 0.23 stream voices: head -> guarded ring, two lanes, SPI $C4/$C8 (G3)
                                            // 0.24 SPI $CC burst writes to Bus 2: streams no longer use SD DMA
                                            // 0.25 SNES window writes go through the write FIFO, not the pins
                                            // 0.26 window writes captured mid-strobe, not at SNES_WR_end
                                            // 0.27 no SNES window on Bus 2 at all; a checksum engine instead
                                            // 0.28 the T5 copy engine, scratch and staging removed
                                            // 0.29 stream rings of any size (W6 size, W12 ring position)
                                            // 0.30 IMA ADPCM voices (mono); 8-bit samples unsigned, as WAV
                                            // 0.31 F1 staging copier: PSRAM -> an 8.5 KB DMA window, read-only
                                            // 0.32 the copier can read Bus 2 ($3C15): the FMV ring moves there
                                            // 0.33 two staging windows ($3C15 bit 1 fills, $3C16 reads): ping-pong
                                            // 0.34 the actor engine (T14): table $3400, regs $3C20, OAM/results $32:6000
                                            // 0.35 the hardware multiplier: 16x16 -> 32, unsigned and signed, regs $3C30
                                            // 0.36 FMV stream port: Bus-2 ring -> 2 KB FIFO, port $33:6000, regs $3C40
                                            // 0.37 the staging copier removed (18 M9K): both FMV modes use the port
                                            // 0.38 the mover: PSRAM -> Bus 2 straight through, regs $3C10 (no M9K)
                                            // 0.39 actor engine option bit 2: no collision (GO only draws)
                                            // 0.40 mixer own-guard voices (W0 bit 30, W7 write index): PSRAM SFX
                                            // 0.41 sound handles: 256 records ($3C60, 4 M9K), a play in one write
                                            // 0.42 the PSRAM SFX feeder in the core (a feed pass at $3C64); records 8 words
                                            // 0.43 PSRAM SFX removed (feeder, own guard, mover job port): handles resident only
                                            // 0.44 loop end + repeat count (W6, W8); handle records loop; stop by handle ($3C64)
                                            // 0.45 pitch override ($3C65/6, a 2.14 ratio on the record's step)
                                            // 0.46 envelopes: H6 volume ADSR, H7 pitch sweep, by time or the whole effect
                                            // 0.48 mode 7 math unit (DSP-1 style), a build option (build-fpga -M7): per-line HDMA tables, point-at, project, pick ($3CC0, $34:6000)
                                            // 0.47 actor sort modes: shuffle (2D, random order and leave-outs), direct (slot = OAM entry); locked actors keep their slot's entry
                                            // 0.49 effects: an echo (8-tap FIR, feedback, ping-pong) and a Freeverb reverb on the mix, delay lines on the second bus; sends in W7 / H2 ($3CE0)
                                            // 0.50 steering: a playing handle's volume, pan and pitch changed live through the play machine ($3CE8-$3CEF), stale steers ignored
                                            // 0.51 PSRAM window: $3CD0 picks the 2 MB at $E0-$FF, reaching the upper 8 MB
                                            // 0.52 actor engine trimmed by default: no collision, the depth sort only; both build options (build-fpga -Collide, -SortModes), reported in $3C20 bits 7-6
                                            // 0.53 the mixer's control engine (hx_mctl.v, mctl.asm): plays, steers, stops and the envelopes in microcode; a play's voice is picked and reserved in the write's clock, and plays queue (16), so none is lost for "busy"
                                            // 0.54 bring-up tools a build option (build-fpga -BringUp, HX_BRINGUP), off by default: the second bus's self-test, SD instruments and checksum, and the SNES clock test; $3C73 bit 0 says they're built
                                            // 0.55 actor engine flags (kept, locked, group pins) and the lean results header in block RAM, not registers: 1,390 LE fewer, same clocks; the mixer engine's LDS takes two clocks (timing)
                                            // 0.56 the SNES address's duplicate filter stages and the read mux's priority chain gone (an AND-OR of the windows); with BRINGUP off, the 65816's lane publish, the write indices' and voice words' read-back: 171 LE fewer
                                            // 0.57 with BRINGUP off, the mover's instruments (retries, bytes and clocks of the last move, $3C19-$3C1F) read 0 and aren't built; the mixer's history rotates through the interpolation (one multiplier source, not four) and its two output saturators are one; each voice's handle in two small block RAMs, not registers (a steer's check lands a clock later, the engine's LDS of it takes three); the tick counter 48 bits: 531 LE fewer
                                            // 0.58 an ADPCM voice's loop-start decoder state kept in its voice RAM, not registers (the loop jump reads it back in two clocks); the control engine's product one register, not two; the MCU's unused read-backs ($F2-$F4, $F9, $FF) gone; with BRINGUP off, the stream port's settings, started count and level read 0; the dead-SNES timer counts the DAC's tick; fitter seed 2: 257 LE fewer
                                            // 0.59 the sound records (256 x 32 bytes) on the second bus at $7E000, not in 8 M9K: a record word's byte 3 queues its four bytes, which go out ahead of the mixer's next accesses; an LDH waits for its word, read while the mixer leaves the port idle. The data region ends at $7E000. 38 of 56 M9K
                                            // 0.60 no delay chain in a block RAM of its own (AUTO_SHIFT_REGISTER_RECOGNITION off): the DAC's 48-bit MCLK delay is registers. 37 of 56 M9K

// the bring-up tools (rev 0.54): off unless build-fpga -BringUp
`ifdef HX_BRINGUP
localparam BRINGUP_ON = 1;
`else
localparam BRINGUP_ON = 0;
`endif
// the 3D core's mixer: music and voice lines only, no control or effects engine (hx_mix LITE)
`ifdef HX_CORE3D
localparam MIX_LITE = 1;
`else
localparam MIX_LITE = 0;
`endif

wire CLK2;
wire DCM_RST = 1'b0;

pll snes_pll(
  .inclk0(CLKIN),
  .c0(CLK2),
  .locked(DCM_LOCKED),
  .areset(DCM_RST)
);

// ---- SNES bus synchronisers (stock depths and filters) ---------------------
reg [6:0]  SNES_READr    = 7'b1111111;
reg [6:0]  SNES_WRITEr   = 7'b1111111;
reg [6:0]  SNES_CPU_CLKr = 7'b0000000;
reg [5:0]  SNES_ROMSELr  = 6'b111111;
reg [23:0] SNES_ADDRr [3:0];

always @(posedge CLK2) begin
  SNES_READr    <= {SNES_READr[5:0],    SNES_READ_IN};
  SNES_WRITEr   <= {SNES_WRITEr[5:0],   SNES_WRITE_IN};
  SNES_CPU_CLKr <= {SNES_CPU_CLKr[5:0], SNES_CPU_CLK_IN};
  SNES_ROMSELr  <= {SNES_ROMSELr[4:0],  SNES_ROMSEL_IN};
  SNES_ADDRr[3] <= SNES_ADDRr[2];
  SNES_ADDRr[2] <= SNES_ADDRr[1];
  SNES_ADDRr[1] <= SNES_ADDRr[0];
  SNES_ADDRr[0] <= SNES_ADDR_IN;
end

reg  [23:0] SNES_ADDR_early; always @(posedge CLK2) SNES_ADDR_early <= SNES_ADDRr[3] & SNES_ADDRr[2];
// stock address.v decodes from one more register stage; keep that timing
reg  [23:0] ADDR_q;          always @(posedge CLK2) ADDR_q <= SNES_ADDR_early;
// Stock also filters the address as stages 5 & 4 of the chain; that is ADDR_q
// on every clock (both are the inputs of four and five clocks ago, ANDed), so
// rev 0.56 uses ADDR_q and drops those two stages
wire [23:0] SNES_ADDR = ADDR_q;

wire SNES_WR_end      = (SNES_WRITEr[6:1] == 6'b000001);
wire SNES_RD_start    = (SNES_READr[6:1]  == 6'b111110);
wire SNES_RD_end      = (SNES_READr[6:1]  == 6'b000001);   // rev 0.36: the stream port pops here
wire SNES_cycle_start = (SNES_CPU_CLKr[6:1] == 6'b000001);
wire SNES_cycle_end   = (SNES_CPU_CLKr[6:1] == 6'b111110);
wire SNES_WRITE       = SNES_WRITEr[2] & SNES_WRITEr[1];
wire SNES_READ        = SNES_READr[2] & SNES_READr[1];
wire SNES_CPU_CLK     = SNES_CPU_CLKr[2] & SNES_CPU_CLKr[1];
wire SNES_ROMSEL      = SNES_ROMSELr[5] & SNES_ROMSELr[4];

reg ReadOrWrite_r; always @(posedge CLK2) ReadOrWrite_r <= ~(SNES_READr[1] & SNES_READr[0] & SNES_WRITEr[1] & SNES_WRITEr[0]);

// ---- address decode ------------------------------------------------------
wire        ROM_HIT     = ~SNES_ROMSEL;
wire        WIN_HIT, WIN_ON;
wire [2:0]  WIN_TOP;
wire [7:0]  win_dout;
hx_win win (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(WIN_HIT),
  .dout(win_dout),
  .in_window(WIN_ON),
  .top(WIN_TOP)
);
wire [23:0] MAPPED_ADDR = {WIN_ON ? WIN_TOP : {1'b0, ~ADDR_q[23] & ADDR_q[22], ADDR_q[21]}, ADDR_q[20:0]};
wire        IS_WRITABLE = (~ADDR_q[23] & ADDR_q[22]) | (|ADDR_q[21:19]);   // P >= 0x080000

// snescmd: $2A00-$2FFF in banks with A22 = 0 (stock decode)
wire CMD_HIT = ({ADDR_q[22], ADDR_q[15:11]} == 6'b0_00101) & (ADDR_q[10:9] != 2'b00);
// signature: $2800-$2807 in banks with A22 = 0
wire SIG_HIT = ({ADDR_q[22], ADDR_q[15:3]} == {1'b0, 13'h0500});
reg [7:0] SIG_DATA;
always @* begin
  case (ADDR_q[2:0])
    3'd0:    SIG_DATA = 8'h48;          // 'H'
    3'd1:    SIG_DATA = 8'h58;          // 'X'
    3'd2:    SIG_DATA = 8'h34;          // '4'
    3'd3:    SIG_DATA = 8'h32;          // '2'
    3'd4:    SIG_DATA = 8'h32;          // '2'
    3'd5:    SIG_DATA = HX422_REV_MAJOR;
    3'd6:    SIG_DATA = HX422_REV_MINOR;
    default: SIG_DATA = 8'hA5;          // check byte
  endcase
end

// the 3D core's mark: $2808-$280F (A22 = 0) read '3' 'D', then its interface's
// revision (0, 1); on the 2D core nothing drives them (open bus)
`ifdef HX_CORE3D
wire ID3_HIT = ({ADDR_q[22], ADDR_q[15:3]} == {1'b0, 13'h0501});
`else
wire ID3_HIT = 1'b0;
`endif
reg [7:0] ID3_DATA;
always @* begin
  case (ADDR_q[2:0])
    3'd0:    ID3_DATA = 8'h33;          // '3'
    3'd1:    ID3_DATA = 8'h44;          // 'D'
    3'd2:    ID3_DATA = 8'h00;          // interface rev 0.1: the windows only
    3'd3:    ID3_DATA = 8'h01;
    default: ID3_DATA = 8'h00;
  endcase
end

// ---- SPI + MCU command interface -------------------------------------------
wire [7:0]  spi_cmd_data;
wire [7:0]  spi_param_data;
wire [7:0]  spi_input_data;
wire [31:0] spi_byte_cnt;
wire [2:0]  spi_bit_cnt;

spi snes_spi(
  .clk(CLK2),
  .MOSI(SPI_MOSI),
  .MISO(SPI_MISO),
  .SSEL(SPI_SS),
  .SCK(SPI_SCK),
  .cmd_ready(spi_cmd_ready),
  .param_ready(spi_param_ready),
  .cmd_data(spi_cmd_data),
  .param_data(spi_param_data),
  .endmessage(spi_endmessage),
  .startmessage(spi_startmessage),
  .input_data(spi_input_data),
  .byte_cnt(spi_byte_cnt),
  .bit_cnt(spi_bit_cnt)
);

wire [23:0] MCU_ADDR;
wire [7:0]  MCU_DOUT;
reg  [7:0]  MCU_DINr;
wire [7:0]  SD_DMA_SRAM_DATA;
wire [1:0]  SD_DMA_TGT;
wire [10:0] SD_DMA_PARTIAL_START;
wire [10:0] SD_DMA_PARTIAL_END;
wire [9:0]  snescmd_addr_mcu;
wire        STR_WR_WE, STR_WR_LANE;
wire [19:0] STR_WR_VAL, STR_RD0, STR_RD1;
wire        MW_WE;
wire [18:0] MW_ADDR;
wire [7:0]  MW_DATA;
wire [7:0]  snescmd_data_out_mcu;
wire [7:0]  snescmd_data_in_mcu;

mcu_cmd #(.CLKTEST(BRINGUP_ON)) snes_mcu_cmd(
  .clk(CLK2),
  .snes_sysclk(SNES_SYSCLK),
  .cmd_ready(spi_cmd_ready),
  .param_ready(spi_param_ready),
  .cmd_data(spi_cmd_data),
  .param_data(spi_param_data),
  .mcu_write(MCU_WRITE),
  .mcu_data_in(MCU_DINr),
  .mcu_data_out(MCU_DOUT),
  .spi_byte_cnt(spi_byte_cnt),
  .spi_bit_cnt(spi_bit_cnt),
  .spi_data_out(spi_input_data),
  .addr_out(MCU_ADDR),
  .SD_DMA_EN(SD_DMA_EN),
  .SD_DMA_STATUS(SD_DMA_STATUS),
  .SD_DMA_NEXTADDR(SD_DMA_NEXTADDR),
  .SD_DMA_SRAM_DATA(SD_DMA_SRAM_DATA),
  .SD_DMA_SRAM_WE(SD_DMA_SRAM_WE),
  .SD_DMA_TGT(SD_DMA_TGT),
  .str_wr_we(STR_WR_WE),
  .str_wr_lane(STR_WR_LANE),
  .str_wr_val(STR_WR_VAL),
  .str_rd0(STR_RD0),
  .str_rd1(STR_RD1),
  .mw_we(MW_WE),
  .mw_addr(MW_ADDR),
  .mw_data(MW_DATA),
  .SD_DMA_PARTIAL(SD_DMA_PARTIAL),
  .SD_DMA_PARTIAL_START(SD_DMA_PARTIAL_START),
  .SD_DMA_PARTIAL_END(SD_DMA_PARTIAL_END),
  .SD_DMA_START_MID_BLOCK(SD_DMA_START_MID_BLOCK),
  .SD_DMA_END_MID_BLOCK(SD_DMA_END_MID_BLOCK),
  .DAC_STATUS(1'b0),
  .MSU_STATUS(8'h00),
  .msu_addressrq(32'h0),
  .msu_trackrq(16'h0),
  .msu_volumerq(8'h00),
  .mcu_rrq(MCU_RRQ),
  .mcu_wrq(MCU_WRQ),
  .mcu_rq_rdy(MCU_RDY),
  .snescmd_addr_out(snescmd_addr_mcu),
  .snescmd_we_out(snescmd_we_mcu),
  .snescmd_data_out(snescmd_data_out_mcu),
  .snescmd_data_in(snescmd_data_in_mcu)
);

// ---- SD DMA (ROM loading) ----------------------------------------------------
wire [2:0]  SD_DMA_DBG_clkcnt;
wire [10:0] SD_DMA_DBG_cyclecnt;

sd_dma snes_sd_dma(
  .CLK(CLK2),
  .SD_DAT(SD_DAT),
  .SD_CLK(SD_CLK),
  .SD_DMA_EN(SD_DMA_EN),
  .SD_DMA_STATUS(SD_DMA_STATUS),
  .SD_DMA_SRAM_WE(SD_DMA_SRAM_WE),
  .SD_DMA_SRAM_DATA(SD_DMA_SRAM_DATA),
  .SD_DMA_NEXTADDR(SD_DMA_NEXTADDR),
  .SD_DMA_PARTIAL(SD_DMA_PARTIAL),
  .SD_DMA_PARTIAL_START(SD_DMA_PARTIAL_START),
  .SD_DMA_PARTIAL_END(SD_DMA_PARTIAL_END),
  .SD_DMA_START_MID_BLOCK(SD_DMA_START_MID_BLOCK),
  .SD_DMA_END_MID_BLOCK(SD_DMA_END_MID_BLOCK),
  .DBG_cyclecnt(SD_DMA_DBG_cyclecnt),
  .DBG_clkcnt(SD_DMA_DBG_clkcnt)
);

// Stock behaviour: an SD DMA into PSRAM owns the whole PSRAM bus for the
// block. Only safe while the SNES isn't reading PSRAM (reset, or parked in
// WRAM), which is how the firmware uses it.
wire SD_DMA_TO_ROM = SD_DMA_STATUS && (SD_DMA_TGT == 2'b00);
// Target 3 (HX-422, G1): the second bus. It never touches PSRAM, so it is
// safe while the 65816 runs; hx_sram2 gives it the RAM_* pins.
wire SD_DMA_TO_SR2 = SD_DMA_STATUS && (SD_DMA_TGT == 2'b11);

// ---- snescmd BRAM ($2A00-$2FFF; SNES port A, MCU port B) ---------------------
wire [7:0] snescmd_dout;

snescmd_buf snescmd (
  .clock(CLK2),
  .wren_a(SNES_WR_end & CMD_HIT),
  .address_a(SNES_ADDR[9:0]),
  .data_a(SNES_DATA),
  .q_a(snescmd_dout),
  .wren_b(snescmd_we_mcu),
  .address_b(snescmd_addr_mcu),
  .data_b(snescmd_data_out_mcu),
  .q_b(snescmd_data_in_mcu)
);

// ---- MCU access slots (stock state machine, MCU requestor only) ----------------
parameter ST_IDLE        = 5'b00001;
parameter ST_MCU_RD_ADDR = 5'b00010;
parameter ST_MCU_RD_END  = 5'b00100;
parameter ST_MCU_WR_ADDR = 5'b01000;
parameter ST_MCU_WR_END  = 5'b10000;

parameter SNES_DEAD_TICKS = 6'd47;      // 1 ms of the DAC's tick
parameter ROM_CYCLE_LEN = 4'd7;

reg [4:0]  STATE = ST_IDLE;
reg [3:0]  ST_MEM_DELAYr;
reg        MCU_RD_PENDr = 0;
reg        MCU_WR_PENDr = 0;
reg [23:0] ROM_ADDRr;
reg        RQ_MCU_RDYr = 1'b1;
assign MCU_RDY = RQ_MCU_RDYr;

wire MCU_WE_HIT = |(STATE & ST_MCU_WR_ADDR);
wire MCU_WR_HIT = |(STATE & (ST_MCU_WR_ADDR | ST_MCU_WR_END));
wire MCU_RD_HIT = |(STATE & (ST_MCU_RD_ADDR | ST_MCU_RD_END));
wire MCU_HIT    = MCU_WR_HIT | MCU_RD_HIT;

// The mover (rev 0.38) reads PSRAM a word at a time, as the staging copier
// did (revs 0.31-0.36). Declared here because the MCU slot machine below
// has to see it: the two never overlap, and the MCU keeps priority (the
// mover only starts with no MCU access running or pending, and the MCU
// only starts with the mover idle).
wire        MV_ACTIVE;
wire [23:0] MV_ADDR;

// PSRAM address mux (stock MK3 wiring): SD DMA > mover > MCU slot > SNES.
// The two chips interleave on address bit 1 (ROM_ADDR22 picks the chip).
wire ROM_ADDR0  = SD_DMA_TO_ROM ? MCU_ADDR[0]    : MV_ACTIVE ? 1'b0
                : MCU_HIT ? ROM_ADDRr[0]    : MAPPED_ADDR[0];
wire ROM_ADDR22 = SD_DMA_TO_ROM ? MCU_ADDR[1]    : MV_ACTIVE ? MV_ADDR[1]
                : MCU_HIT ? ROM_ADDRr[1]    : MAPPED_ADDR[1];
assign ROM_ADDR = SD_DMA_TO_ROM ? MCU_ADDR[23:2] : MV_ACTIVE ? MV_ADDR[23:2]
                : MCU_HIT ? ROM_ADDRr[23:2] : MAPPED_ADDR[23:2];

reg free_strobe = 0;
always @(posedge CLK2) begin
  free_strobe <= 1'b0;
  if (SNES_cycle_start) free_strobe <= ~ROM_HIT;
end
wire free_slot = (SNES_cycle_end | free_strobe) & ~SD_DMA_TO_ROM;

// SNES "dead" (held in reset, no CPU clock): let the MCU use every slot
// rev 0.58: counts the DAC's frame tick (46.875 kHz), not clocks: 47 ticks
// is 1.0 ms, give or take a tick
wire       SAMPLE_REQ;
reg  [5:0] SNES_DEAD_CNTr = 0;
reg        SNES_DEADr = 1;
always @(posedge CLK2) begin
  if (SNES_CPU_CLKr[1]) SNES_DEAD_CNTr <= 6'd0;
  else if (SAMPLE_REQ & ~&SNES_DEAD_CNTr) SNES_DEAD_CNTr <= SNES_DEAD_CNTr + 6'd1;
end
always @(posedge CLK2) begin
  if (SNES_CPU_CLKr[1]) SNES_DEADr <= 1'b0;
  else if (SNES_DEAD_CNTr >= SNES_DEAD_TICKS) SNES_DEADr <= 1'b1;
end

always @(posedge CLK2) begin
  if (MCU_RRQ) begin
    MCU_RD_PENDr <= 1'b1;
    RQ_MCU_RDYr  <= 1'b0;
    ROM_ADDRr    <= MCU_ADDR;
  end else if (MCU_WRQ) begin
    MCU_WR_PENDr <= 1'b1;
    RQ_MCU_RDYr  <= 1'b0;
    ROM_ADDRr    <= MCU_ADDR;
  end else if (STATE & (ST_MCU_RD_END | ST_MCU_WR_END)) begin
    MCU_RD_PENDr <= 1'b0;
    MCU_WR_PENDr <= 1'b0;
    RQ_MCU_RDYr  <= 1'b1;
  end
end

always @(posedge CLK2) begin
  if (SNES_DEADr & SNES_CPU_CLKr[1]) STATE <= ST_IDLE; // SNES came alive: restart the access
  else
  case (STATE)
    ST_IDLE: begin
      STATE <= ST_IDLE;
      if ((free_slot | SNES_DEADr) & ~MV_ACTIVE) begin
        if (MCU_RD_PENDr) begin
          STATE <= ST_MCU_RD_ADDR;
          ST_MEM_DELAYr <= ROM_CYCLE_LEN;
        end else if (MCU_WR_PENDr) begin
          STATE <= ST_MCU_WR_ADDR;
          ST_MEM_DELAYr <= ROM_CYCLE_LEN;
        end
      end
    end
    ST_MCU_RD_ADDR: begin
      STATE <= ST_MCU_RD_ADDR;
      ST_MEM_DELAYr <= ST_MEM_DELAYr - 1;
      if (ST_MEM_DELAYr == 0) STATE <= ST_MCU_RD_END;
      MCU_DINr <= (ROM_ADDR0 ? ROM_DATA[7:0] : ROM_DATA[15:8]);
    end
    ST_MCU_WR_ADDR: begin
      STATE <= ST_MCU_WR_ADDR;
      ST_MEM_DELAYr <= ST_MEM_DELAYr - 1;
      if (ST_MEM_DELAYr == 0) STATE <= ST_MCU_WR_END;
    end
    ST_MCU_RD_END, ST_MCU_WR_END: begin
      STATE <= ST_IDLE;
    end
    default: STATE <= ST_IDLE;
  endcase
end

// ---- PSRAM data and strobes (stock MK3 wiring) ----------------------------------
assign ROM_1CE  = ROM_ADDR22;
assign ROM_2CE  = ~ROM_ADDR22;
assign ROM_ZZ   = 1'b1;
assign ROM_OE   = 1'b0;          // always on, as stock has it

reg MCU_WRITE_1; always @(posedge CLK2) MCU_WRITE_1 <= MCU_WRITE;

// The SNES only drives PSRAM data for writes it is allowed to make. (Stock
// drives it for any cartridge write, fighting the PSRAM on read-only areas.)
wire SNES_WR_ROM = ROM_HIT & IS_WRITABLE & ~SNES_WRITE;
wire [7:0] ROM_DOUT = SD_DMA_TO_ROM ? MCU_DOUT
                    : SNES_WR_ROM   ? SNES_DATA
                    : MCU_DOUT;
// The mover only reads PSRAM, so while it owns the bus nothing drives the
// data and the write strobe stays high: a SNES write that lands in a move
// (the 65816 should be in WRAM) is dropped rather than written at the
// mover's address.
wire ROM_DRIVE = SD_DMA_TO_ROM ? ~MCU_WRITE_1
               : MV_ACTIVE ? 1'b0
               : (SNES_WR_ROM | MCU_WR_HIT);

assign ROM_DATA[7:0]  = (ROM_ADDR0 & ROM_DRIVE)  ? ROM_DOUT : 8'bZ;
assign ROM_DATA[15:8] = (~ROM_ADDR0 & ROM_DRIVE) ? ROM_DOUT : 8'bZ;

assign ROM_WE = SD_DMA_TO_ROM ? MCU_WRITE
              : MV_ACTIVE ? 1'b1
              : (ROM_HIT & IS_WRITABLE & SNES_CPU_CLK) ? SNES_WRITE
              : MCU_WE_HIT ? 1'b0
              : 1'b1;

// Byte lanes: one for a byte access, both for the mover's words.
assign ROM_BHE = MV_ACTIVE ? 1'b0 : ROM_ADDR0;
assign ROM_BLE = MV_ACTIVE ? 1'b0 : ~ROM_ADDR0;

// ---- the mover (rev 0.38): PSRAM -> Bus 2, docs/sram-collision-sfx.md -------
// Started and polled by a WRAM routine during a short release, like the T5
// engine and the copier before it: cycle stealing under a PSRAM-executing
// CPU failed on this cart at rev 0.7-0.9.
wire       MV_REG_HIT, MV_BUSY;
wire       MV_B2_REQ, MV_B2_ACK;
wire [18:0] MV_B2_ADDR;
wire [7:0] MV_B2_DATA;
wire [7:0] mv_dout;
wire       MV_SLOT = (STATE == ST_IDLE) & ~MCU_RD_PENDr & ~MCU_WR_PENDr;

hx_mover #(.CYCLE_LEN(ROM_CYCLE_LEN), .BRINGUP(BRINGUP_ON)) mover (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(MV_REG_HIT),
  .dout(mv_dout),
  .slot(MV_SLOT),
  .blocked(SD_DMA_TO_ROM),
  .active(MV_ACTIVE),
  .psram_addr(MV_ADDR),
  .rom_data_in(ROM_DATA),
  .busy(MV_BUSY),
  .b2_req(MV_B2_REQ),
  .b2_addr(MV_B2_ADDR),
  .b2_data(MV_B2_DATA),
  .b2_ack(MV_B2_ACK)
);

// ---- system block (T4): ISR/vector BRAM, armed intercept, tick counter ------
wire       SYS_HIT, VEC_HIT, SYS_ARMED;
wire [7:0] sys_dout;

hx_sys sys (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .addr_ram(SNES_ADDR[9:0]),
  .rd_start(SNES_RD_start),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .snes_dead(SNES_DEADr),
  .sys_hit(SYS_HIT),
  .vec_hit(VEC_HIT),
  .dout(sys_dout),
  .armed_o(SYS_ARMED)
);

// ---- Bus 2 SRAM (G0): window + self-test --------------------------------------
wire       SR2_REG_HIT;
wire [7:0] sr2_dout;
wire [7:0] SR2_DOUT;
wire       SR2_DRIVE;
wire       MX_REQ, MX_ACK, MX_WE;
wire [18:0] MX_ADDR;
wire [7:0] MX_WDATA;
wire [7:0] MX_RDATA;
wire       AE_B2_REQ, AE_B2_ACK;
wire [18:0] AE_B2_ADDR;
wire [7:0] AE_B2_RDATA;
wire       AE_B2_WE;                      // the 3D core writes through the actor engine's port
wire [7:0] AE_B2_WDATA;
wire       MB_OVR;                        // the 3D core answers the player's mailbox ($2BCC-$2BCF)
wire       FS_B2_REQ, FS_B2_ACK;
wire [18:0] FS_B2_ADDR;
wire [7:0] FS_B2_RDATA;

hx_sram2 #(.BRINGUP(BRINGUP_ON)) sram2 (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(SR2_REG_HIT),
  .dout(sr2_dout),
  .sd_active(SD_DMA_TO_SR2),
  .sd_addr(MCU_ADDR[18:0]),
  .sd_data(MCU_DOUT),
  .sd_we_n(SD_DMA_SRAM_WE),
  .mw_we(MW_WE),
  .mw_addr(MW_ADDR),
  .mw_data(MW_DATA),
  .mx_req(MX_REQ),
  .mx_addr(MX_ADDR),
  .mx_we(MX_WE),
  .mx_wdata(MX_WDATA),
  .mx_ack(MX_ACK),
  .mx_rdata(MX_RDATA),
  .mv_req(MV_B2_REQ),
  .mv_addr(MV_B2_ADDR),
  .mv_data(MV_B2_DATA),
  .mv_ack(MV_B2_ACK),
  .fs_req(FS_B2_REQ),
  .fs_addr(FS_B2_ADDR),
  .fs_ack(FS_B2_ACK),
  .fs_rdata(FS_B2_RDATA),
  .ae_req(AE_B2_REQ),
  .ae_addr(AE_B2_ADDR),
  .ae_ack(AE_B2_ACK),
  .ae_rdata(AE_B2_RDATA),
  .ae_we(AE_B2_WE),
  .ae_wdata(AE_B2_WDATA),
  .ram_addr(RAM_ADDR),
  .ram_dout(SR2_DOUT),
  .ram_drive(SR2_DRIVE),
  .ram_we_n(RAM_WE),
  .ram_oe_n(RAM_OE),
  .ram_din(RAM_DATA)
);
assign RAM_DATA = SR2_DRIVE ? SR2_DOUT : 8'bZ;

// ---- the actor engine (T14): depth sort, fair flicker, OAM, collision ---------
// Table $3400-$3BFF, registers $3C20-$3C2B, OAM image $32:6000, results
// $32:6800 (hx_ae_if.v); descriptors and masks from the second bus. Two build
// options (rev 0.52), off unless asked for: HX_AE_COLLIDE (build-fpga -Collide)
// builds the collider in, HX_AE_MODES (-SortModes) the shuffle and direct
// sorts. Without them the engine draws only, in depth order. ------------------
wire       AE_HIT;
wire [7:0] ae_dout;
`ifdef HX_AE_COLLIDE
localparam AE_COLLIDE = 1;
`else
localparam AE_COLLIDE = 0;
`endif
`ifdef HX_AE_MODES
localparam AE_MODES = 1;
`else
localparam AE_MODES = 0;
`endif

`ifdef HX_CORE3D
// ---- the 3D core (build-fpga -Core3D): its windows in the actor engine's place
// (hx_3d_if.v, docs/3d-core.md); the engine and renderer come later ------------
hx_3d_if w3d (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .addr_lo(SNES_ADDR[10:0]),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .hit(AE_HIT),
  .dout(ae_dout),
  .mb_ovr(MB_OVR),
  .b2_req(AE_B2_REQ),                     // the scene read, the frame records written into the player's ring
  .b2_we(AE_B2_WE),
  .b2_addr(AE_B2_ADDR),
  .b2_wdata(AE_B2_WDATA),
  .b2_ack(AE_B2_ACK),
  .b2_rdata(AE_B2_RDATA)
);
`else
assign MB_OVR = 1'b0;
assign AE_B2_WE = 1'b0;
assign AE_B2_WDATA = 8'd0;
hx_ae_if #(.COLLIDE(AE_COLLIDE), .MODES(AE_MODES)) actor (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .addr_lo(SNES_ADDR[16:0]),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .hit(AE_HIT),
  .dout(ae_dout),
  .b2_req(AE_B2_REQ),
  .b2_addr(AE_B2_ADDR),
  .b2_ack(AE_B2_ACK),
  .b2_rdata(AE_B2_RDATA)
);
`endif

// ---- the FMV stream port (rev 0.36): the two-layer FMV's ring, read in order --
// Data port $33:6000-$7FFF (any read pops the next byte), registers
// $3C40-$3C58 (hx_fstream.v).
wire       FS_HIT, FS_REG_HIT;
wire [7:0] fs_dout;

hx_fstream #(.BRINGUP(BRINGUP_ON)) fstream (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .rd_start(SNES_RD_start),
  .rd_end(SNES_RD_end),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .data_hit(FS_HIT),
  .reg_hit(FS_REG_HIT),
  .dout(fs_dout),
  .b2_req(FS_B2_REQ),
  .b2_addr(FS_B2_ADDR),
  .b2_ack(FS_B2_ACK),
  .b2_rdata(FS_B2_RDATA)
);

// ---- the hardware multiplier (rev 0.35): $3C30-$3C3B -----------------------
wire       MUL_HIT;
wire [7:0] mul_dout;

hx_mul mul (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(MUL_HIT),
  .dout(mul_dout)
);

// ---- the mode 7 math unit (rev 0.48): registers $3CC0-$3CDF, table and points
// at $34:6000 (hx_m7_if.v; the engine is fpga/cores/m7/hx_m7.v). A build
// option (HX_M7, build-fpga -M7): without it, $3CC0 reads $80, "not built in",
// and the ~1,150 LE are free. --------------------------------------------------
wire       M7_HIT;
wire [7:0] m7_dout;

`ifdef HX_M7
hx_m7_if m7 (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .hit(M7_HIT),
  .dout(m7_dout)
);
`else
assign M7_HIT  = ~ADDR_q[22] & (ADDR_q[15:0] == 16'h3CC0);
assign m7_dout = 8'h80;
`endif

// ---- the serial mixer and the DAC stage (G2) ----------------------------------
wire       MIX_HIT, MIX_EN;
wire [7:0] mix_dout;
wire signed [15:0] MIX_L, MIX_R;

`ifdef HX_CORE3D
// the 3D core's music: one stereo stream at the DAC's rate, no voices (hx_pcm.v)
hx_pcm mix (
  .clk(CLK2),

  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(MIX_HIT),
  .dout(mix_dout),
  .tick(SAMPLE_REQ),
  .mix_en(MIX_EN),
  .out_l(MIX_L),
  .out_r(MIX_R),
  .mx_req(MX_REQ),
  .mx_addr(MX_ADDR),
  .mx_we(MX_WE),
  .mx_wdata(MX_WDATA),
  .mx_ack_in(MX_ACK),
  .mx_rdata(MX_RDATA),
  .mcu_wr_we(STR_WR_WE),
  .mcu_wr_lane(STR_WR_LANE),
  .mcu_wr_val(STR_WR_VAL),
  .rd0(STR_RD0),
  .rd1(STR_RD1)
);
`else
hx_mix #(.BRINGUP(BRINGUP_ON), .LITE(MIX_LITE)) mix (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .reg_hit(MIX_HIT),
  .dout(mix_dout),
  .tick(SAMPLE_REQ),
  .mix_en(MIX_EN),
  .out_l(MIX_L),
  .out_r(MIX_R),
  .mx_req(MX_REQ),
  .mx_addr(MX_ADDR),
  .mx_we(MX_WE),
  .mx_wdata(MX_WDATA),
  .mx_ack_in(MX_ACK),
  .mx_rdata(MX_RDATA),
  .mcu_wr_we(STR_WR_WE),
  .mcu_wr_lane(STR_WR_LANE),
  .mcu_wr_val(STR_WR_VAL),
  .rd0(STR_RD0),
  .rd1(STR_RD1)
);
`endif

hx_dac dac (
  .clk(CLK2),
  .sample_req(SAMPLE_REQ),
  .mix_en(MIX_EN),
  .mix_l(MIX_L),
  .mix_r(MIX_R),
  .mclk_out(DAC_MCLK),
  .lrck_out(DAC_LRCK),
  .sclk_out(),             // mk3 leaves the bit clock unconnected, as stock does
  .sdout(DAC_SDOUT)
);

// ---- SNES data bus ---------------------------------------------------------
// VEC_HIT wins over PSRAM: an armed vector fetch reads BRAM even while the
// SD DMA owns PSRAM. The windows don't overlap, so the read is an AND-OR of
// them, not a priority chain (rev 0.56), with one exception kept: a built-in
// mode 7 unit's $3CC0-$3CDF covers the window register at $3CD0, and wins.
wire       ANY_HIT = SIG_HIT | ID3_HIT | CMD_HIT | SYS_HIT | VEC_HIT | MV_REG_HIT | SR2_REG_HIT | MIX_HIT
                   | AE_HIT | MUL_HIT | M7_HIT | WIN_HIT | FS_HIT | FS_REG_HIT;
wire [7:0] RD_DATA = ({8{SIG_HIT}}               & SIG_DATA)
                   | ({8{ID3_HIT}}               & ID3_DATA)
                   | ({8{CMD_HIT & ~MB_OVR}}     & snescmd_dout)
                   | ({8{SYS_HIT | VEC_HIT}}     & sys_dout)
                   | ({8{MV_REG_HIT}}            & mv_dout)
                   | ({8{SR2_REG_HIT}}           & sr2_dout)
                   | ({8{MIX_HIT}}               & mix_dout)
                   | ({8{AE_HIT}}                & ae_dout)
                   | ({8{MUL_HIT}}               & mul_dout)
                   | ({8{M7_HIT}}                & m7_dout)
                   | ({8{WIN_HIT & ~M7_HIT}}     & win_dout)
                   | ({8{FS_HIT | FS_REG_HIT}}   & fs_dout)
                   | ({8{~ANY_HIT}}              & (ROM_ADDR0 ? ROM_DATA[7:0] : ROM_DATA[15:8]));
assign SNES_DATA = ~SNES_READ ? RD_DATA : 8'bZ;

// transceiver enable (active low): on for cartridge accesses and our
// register windows, off otherwise so we never fight WRAM or the PPU
assign SNES_DATABUS_OE = ((CMD_HIT | SIG_HIT | ID3_HIT | SYS_HIT | MV_REG_HIT | SR2_REG_HIT | MIX_HIT | AE_HIT | WIN_HIT | MUL_HIT | M7_HIT | FS_HIT | FS_REG_HIT) & ReadOrWrite_r) ? 1'b0
                       : (SNES_ROMSEL | (SNES_READ & SNES_WRITE));
// direction: 1 = FPGA -> SNES, only while the SNES reads
assign SNES_DATABUS_DIR = ~SNES_READ;

assign SNES_IRQ  = 1'b0;

endmodule
