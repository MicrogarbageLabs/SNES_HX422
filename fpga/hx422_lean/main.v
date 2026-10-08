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
//  i.e. P = {0, ~A23 & A22, A[21:0]}, selected by /ROMSEL alone. PSRAM
//  0x7E0000-0x7FFFFF sits behind the WRAM banks and is unreachable, as on
//  any ExHiROM cart. Reset vectors and the header come from PSRAM 0x00FFxx,
//  so ROM images use the HiROM layout.
//
//  Writes: allowed for P >= 0x080000. The low 512 KB is the code region and
//  read-only from the SNES (the MCU can still load it).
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

  /* Bus 2 (not used; left undriven exactly as stock does) */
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
localparam [7:0] HX422_REV_MINOR = 8'd13;   // 0.12 T8 mixer, queues and filler; 0.13 staging 16 KB across two banks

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
reg [23:0] SNES_ADDRr [5:0];

always @(posedge CLK2) begin
  SNES_READr    <= {SNES_READr[5:0],    SNES_READ_IN};
  SNES_WRITEr   <= {SNES_WRITEr[5:0],   SNES_WRITE_IN};
  SNES_CPU_CLKr <= {SNES_CPU_CLKr[5:0], SNES_CPU_CLK_IN};
  SNES_ROMSELr  <= {SNES_ROMSELr[4:0],  SNES_ROMSEL_IN};
  SNES_ADDRr[5] <= SNES_ADDRr[4];
  SNES_ADDRr[4] <= SNES_ADDRr[3];
  SNES_ADDRr[3] <= SNES_ADDRr[2];
  SNES_ADDRr[2] <= SNES_ADDRr[1];
  SNES_ADDRr[1] <= SNES_ADDRr[0];
  SNES_ADDRr[0] <= SNES_ADDR_IN;
end

wire [23:0] SNES_ADDR = SNES_ADDRr[5] & SNES_ADDRr[4];
reg  [23:0] SNES_ADDR_early; always @(posedge CLK2) SNES_ADDR_early <= SNES_ADDRr[3] & SNES_ADDRr[2];
// stock address.v decodes from one more register stage; keep that timing
reg  [23:0] ADDR_q;          always @(posedge CLK2) ADDR_q <= SNES_ADDR_early;

wire SNES_WR_end      = (SNES_WRITEr[6:1] == 6'b000001);
wire SNES_RD_start    = (SNES_READr[6:1]  == 6'b111110);
wire SNES_cycle_start = (SNES_CPU_CLKr[6:1] == 6'b000001);
wire SNES_cycle_end   = (SNES_CPU_CLKr[6:1] == 6'b111110);
wire SNES_WRITE       = SNES_WRITEr[2] & SNES_WRITEr[1];
wire SNES_READ        = SNES_READr[2] & SNES_READr[1];
wire SNES_CPU_CLK     = SNES_CPU_CLKr[2] & SNES_CPU_CLKr[1];
wire SNES_ROMSEL      = SNES_ROMSELr[5] & SNES_ROMSELr[4];

reg ReadOrWrite_r; always @(posedge CLK2) ReadOrWrite_r <= ~(SNES_READr[1] & SNES_READr[0] & SNES_WRITEr[1] & SNES_WRITEr[0]);

// ---- address decode ------------------------------------------------------
wire        ROM_HIT     = ~SNES_ROMSEL;
wire [23:0] MAPPED_ADDR = {1'b0, ~ADDR_q[23] & ADDR_q[22], ADDR_q[21:0]};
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

// ---- SPI + MCU command interface -------------------------------------------
wire [7:0]  spi_cmd_data;
wire [7:0]  spi_param_data;
//  What the ARM reads back over SPI. mcu_cmd answers everything except the
//  stream read-position opcodes, which hx_stream_cmd claims by raising
//  dout_en -- so mcu_cmd stays untouched and every stock command still
//  answers exactly as before.
//
//  Declared here rather than beside the stream block below, because
//  Verilog-2001 has no forward references and that block is 400 lines
//  further down. The instantiation stays with the rest of the stream
//  wiring; only these four names have to come first.
wire [7:0]  spi_input_data_mcu;
wire  [7:0] STR_DOUT;
wire        STR_DOUT_EN;
wire [7:0]  spi_input_data = STR_DOUT_EN ? STR_DOUT : spi_input_data_mcu;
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
wire [7:0]  snescmd_data_out_mcu;
wire [7:0]  snescmd_data_in_mcu;

mcu_cmd snes_mcu_cmd(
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
  .spi_data_out(spi_input_data_mcu),
  .addr_out(MCU_ADDR),
  .SD_DMA_EN(SD_DMA_EN),
  .SD_DMA_STATUS(SD_DMA_STATUS),
  .SD_DMA_NEXTADDR(SD_DMA_NEXTADDR),
  .SD_DMA_SRAM_DATA(SD_DMA_SRAM_DATA),
  .SD_DMA_SRAM_WE(SD_DMA_SRAM_WE),
  .SD_DMA_TGT(SD_DMA_TGT),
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

parameter SNES_DEAD_TIMEOUT = 17'd96000; // 1 ms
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

// Whichever engine the arbiter has granted drives these (T8). Declared up
// here because the address mux below is the first thing to use them.
wire        ARB_REQ, ARB_WE;
wire [23:0] ARB_ADDR;
wire [15:0] ARB_WDATA, ARB_RDATA;
wire        ARB_ACK;

// PSRAM address mux (stock MK3 wiring): SD DMA > MCU slot > SNES. The two
// chips interleave on address bit 1 (ROM_ADDR22 picks the chip).
// Priority: SD DMA, then the granted engine, then an MCU slot, then the SNES.
wire ROM_ADDR0  = SD_DMA_TO_ROM ? MCU_ADDR[0]    : ENG_ACTIVE ? 1'b0
                : MCU_HIT ? ROM_ADDRr[0]    : MAPPED_ADDR[0];
wire ROM_ADDR22 = SD_DMA_TO_ROM ? MCU_ADDR[1]    : ENG_ACTIVE ? ARB_ADDR[1]
                : MCU_HIT ? ROM_ADDRr[1]    : MAPPED_ADDR[1];
assign ROM_ADDR = SD_DMA_TO_ROM ? MCU_ADDR[23:2] : ENG_ACTIVE ? ARB_ADDR[23:2]
                : MCU_HIT ? ROM_ADDRr[23:2] : MAPPED_ADDR[23:2];

reg free_strobe = 0;
always @(posedge CLK2) begin
  free_strobe <= 1'b0;
  if (SNES_cycle_start) free_strobe <= ~ROM_HIT;
end
wire free_slot = (SNES_cycle_end | free_strobe) & ~SD_DMA_TO_ROM;

// Declared here because the MCU slot machine below has to see the engine:
// the two share the same free slots, and the MCU keeps priority (T6).
wire ENG_ACTIVE;
wire ENG_ABORTS;
reg  ENG_ABORTS_d = 1'b0;
always @(posedge CLK2) ENG_ABORTS_d <= ENG_ABORTS;
wire ENG_ABORT_PULSE = ENG_ABORTS ^ ENG_ABORTS_d;

// Bring-up: is the CPU clock actually reaching us, and how often has the
// core decided it was gone? A dead-clock verdict makes hx_sys ignore every
// write to ARMED and YIELD, so a wrong one disables the vblank handler and
// the audio refill window at once, with no other sign.
reg [15:0] CPU_CLK_EDGES = 0;
reg [15:0] DEAD_EVENTS   = 0;
reg        SNES_DEAD_d   = 1'b1;
always @(posedge CLK2) begin
  if (SNES_CPU_CLKr[2:1] == 2'b01) CPU_CLK_EDGES <= CPU_CLK_EDGES + 16'd1;
  SNES_DEAD_d <= SNES_DEADr;
  if (SNES_DEADr & ~SNES_DEAD_d)   DEAD_EVENTS <= DEAD_EVENTS + 16'd1;
end

// SNES "dead" (held in reset, no CPU clock): let the MCU use every slot
reg [17:0] SNES_DEAD_CNTr = 0;
reg        SNES_DEADr = 1;
always @(posedge CLK2) begin
  if (~SNES_CPU_CLKr[1]) SNES_DEAD_CNTr <= SNES_DEAD_CNTr + 1;
  else                   SNES_DEAD_CNTr <= 18'h0;
end
always @(posedge CLK2) begin
  if (SNES_CPU_CLKr[1]) SNES_DEADr <= 1'b0;
  else if (SNES_DEAD_CNTr > SNES_DEAD_TIMEOUT) SNES_DEADr <= 1'b1;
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
      if ((free_slot | SNES_DEADr) & ~ENG_ACTIVE) begin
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
// Always on, as stock has it, except while the engine drives the bus for
// a write: otherwise the chip drives its output into the FPGA's data for
// the setup and hold cycles either side of the write strobe.
assign ROM_OE   = ENG_DRIVE;

reg MCU_WRITE_1; always @(posedge CLK2) MCU_WRITE_1 <= MCU_WRITE;

// The SNES only drives PSRAM data for writes it is allowed to make. (Stock
// drives it for any cartridge write, fighting the PSRAM on read-only areas.)
wire SNES_WR_ROM = ROM_HIT & IS_WRITABLE & ~SNES_WRITE;
wire [7:0] ROM_DOUT = SD_DMA_TO_ROM ? MCU_DOUT
                    : SNES_WR_ROM   ? SNES_DATA
                    : MCU_DOUT;
wire ROM_DRIVE = SD_DMA_TO_ROM ? ~MCU_WRITE_1
               : (SNES_WR_ROM | MCU_WR_HIT);

// The engine writes whole 16-bit words, so it drives both lanes at once.
// Gated on the SD DMA too: the engine takes a cycle to abort, and without
// this it would drive the data bus against the DMA for that cycle.
wire ENG_DRIVE = ENG_ACTIVE & ARB_WE & ~SD_DMA_TO_ROM;
assign ROM_DATA[7:0]  = ENG_DRIVE ? ENG_ROM_DOUT[7:0]
                      : (ROM_ADDR0 & ROM_DRIVE)  ? ROM_DOUT : 8'bZ;
assign ROM_DATA[15:8] = ENG_DRIVE ? ENG_ROM_DOUT[15:8]
                      : (~ROM_ADDR0 & ROM_DRIVE) ? ROM_DOUT : 8'bZ;

assign ROM_WE = SD_DMA_TO_ROM ? MCU_WRITE
              : ENG_ACTIVE ? ENG_ROM_WE_N
              : (ROM_HIT & IS_WRITABLE & SNES_CPU_CLK) ? SNES_WRITE
              : MCU_WE_HIT ? 1'b0
              : 1'b1;

// Byte lanes: one for a byte access, both for the engine's words.
assign ROM_BHE = ENG_ACTIVE ? 1'b0 : ROM_ADDR0;
assign ROM_BLE = ENG_ACTIVE ? 1'b0 : ~ROM_ADDR0;

// ---- copy engine, scratch and staging (T5) ---------------------------------
wire        SCRATCH_HIT, STAGE_HIT, EREG_HIT, ENG_BUSY;
wire  [7:0] eng_dout;
wire        ENG_REQ, ENG_WE;
wire [23:0] ENG_ADDR;
wire [15:0] ENG_WDATA;
wire [15:0] ENG_RDATA_W;
wire        ENG_ACK_W;
wire        ENG_HIT = SCRATCH_HIT | STAGE_HIT | EREG_HIT;

hx_engine eng (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .addr_low(SNES_ADDR[15:0]),
  .rd_start(SNES_RD_start),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .scratch_hit(SCRATCH_HIT),
  .stage_hit(STAGE_HIT),
  .ereg_hit(EREG_HIT),
  .dout(eng_dout),
  .psram_req(ENG_REQ),
  .psram_we(ENG_WE),
  .psram_addr(ENG_ADDR),
  .psram_wdata(ENG_WDATA),
  .psram_rdata(ENG_RDATA_W),
  .psram_ack(ENG_ACK_W),
  .psram_abort(ENG_ABORT_PULSE),
  .busy(ENG_BUSY)
);

// The engine's PSRAM accesses: its own module, so the handshake, the byte
// lanes and the cycle timing can be simulated (tb/hx_eng_psram_tb.v).
wire [15:0] ENG_ROM_DOUT;
wire        ENG_ROM_WE_N;

// T6, as the plan has it: the engine is RELEASE-gated. It takes the bus
// whenever it has work, exactly as the SD DMA does, and the game only
// starts a job with the 65816 parked off PSRAM (the release stub can now
// start one itself, so a copy and a card read overlap). What it must not
// do is corrupt the SNES, and that is handled by abort-and-retry against
// SD_DMA_TO_ROM rather than by cycle stealing.
//
// Cycle stealing was tried and does not work on this cart: at rev 0.7
// (cycle ends plus whole free cycles), 0.8 (whole free cycles only) and
// 0.9 (cycle ends only, the window stock uses for MSU streaming), a
// SINGLE engine access while the 65816 executed from PSRAM killed it --
// measured with the access counters, which had not moved when the CPU
// died. Left out rather than left half-working.
wire ENG_SLOT = 1'b1;

// Since T8 the port is shared: the copy engine and the audio queue filler
// take turns, one access at a time.
hx_psram_arb arb (
  .clk(CLK2),
  .r0_req(ENG_REQ), .r0_we(ENG_WE), .r0_addr(ENG_ADDR),
  .r0_wdata(ENG_WDATA), .r0_ack(ENG_ACK_W), .r0_rdata(ENG_RDATA_W),
  .r1_req(FILL_REQ), .r1_we(FILL_WE), .r1_addr(FILL_ADDR),
  .r1_wdata(FILL_WDATA), .r1_ack(FILL_ACK), .r1_rdata(FILL_RDATA),
  .p_req(ARB_REQ), .p_we(ARB_WE), .p_addr(ARB_ADDR), .p_wdata(ARB_WDATA),
  .p_ack(ARB_ACK), .p_rdata(ARB_RDATA), .p_active(ENG_ACTIVE)
);

hx_eng_psram #(.CYCLE_LEN(ROM_CYCLE_LEN)) eng_psram (
  .clk(CLK2),
  .slot(ENG_SLOT),
  .blocked(SD_DMA_TO_ROM),
  .aborts_o(ENG_ABORTS),
  .req(ARB_REQ),
  .we(ARB_WE),
  .wdata(ARB_WDATA),
  .rdata(ARB_RDATA),
  .ack(ARB_ACK),
  .active(ENG_ACTIVE),
  .rom_data_in(ROM_DATA),
  .rom_data_out(ENG_ROM_DOUT),
  .rom_we_n(ENG_ROM_WE_N)
);

// ---- system block (T4): ISR/vector BRAM, armed intercept, tick counter ------
wire       SYS_HIT, VEC_HIT, SYS_ARMED, SYS_YIELD, SYS_RESET;
wire [7:0] sys_dout;

hx_sys sys (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .addr_ram(SNES_ADDR[9:0]),
  .rd_start(SNES_RD_start),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .snes_dead(SYS_RESET),
  .sys_hit(SYS_HIT),
  .vec_hit(VEC_HIT),
  .dout(sys_dout),
  .armed_o(SYS_ARMED),
  .yield_o(SYS_YIELD),
  .reset_o(SYS_RESET),
  .clk_edges(CPU_CLK_EDGES),
  .dead_events(DEAD_EVENTS)
);

// ---- SNES data bus ---------------------------------------------------------
// VEC_HIT wins over PSRAM: an armed vector fetch reads BRAM even while the
// SD DMA owns PSRAM.
assign SNES_DATA = ~SNES_READ ? (SIG_HIT ? SIG_DATA
                               : CMD_HIT ? snescmd_dout
                               : (SYS_HIT | VEC_HIT) ? sys_dout
                               : ENG_HIT ? eng_dout
                               : DREG_HIT ? dac_dout
                               : AREG_HIT ? aud_dout
                               : (ROM_ADDR0 ? ROM_DATA[7:0] : ROM_DATA[15:8]))
                              : 8'bZ;

// transceiver enable (active low): on for cartridge accesses and our
// register windows, off otherwise so we never fight WRAM or the PPU
assign SNES_DATABUS_OE = ((CMD_HIT | SIG_HIT | SYS_HIT | ENG_HIT | DREG_HIT | AREG_HIT) & ReadOrWrite_r) ? 1'b0
                       : (SNES_ROMSEL | (SNES_READ & SNES_WRITE));
// direction: 1 = FPGA -> SNES, only while the SNES reads
assign SNES_DATABUS_DIR = ~SNES_READ;

assign SNES_IRQ  = 1'b0;

// ---- audio output stage and the test tone (T7) -----------------------------
wire       DREG_HIT;
wire [7:0] dac_dout;

hx_dac dac (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .dreg_hit(DREG_HIT),
  .dout(dac_dout),
  .sample_req(SAMPLE_REQ),
  .mix_en(MIX_EN),
  .mix_l(MIX_L),
  .mix_r(MIX_R),
  .mclk_out(DAC_MCLK),
  .lrck_out(DAC_LRCK),
  .sclk_out(),             // mk3 leaves the bit clock unconnected, as stock does
  .sdout(DAC_SDOUT)
);

// ---- the mixer, its queues and the queue filler (T8) -----------------------
wire       AREG_HIT, MIX_EN, SAMPLE_REQ;
wire [7:0] aud_dout;
wire signed [15:0] MIX_L, MIX_R;
wire       FILL_REQ, FILL_WE, FILL_ACK;
wire [23:0] FILL_ADDR;
wire [15:0] FILL_WDATA, FILL_RDATA;

// ---- the stream lanes (T9) ---------------------------------------------------
//  Two 1,024-sample lanes of 16-bit audio that the ARM fills over SPI and the
//  queue filler reads. PSRAM is not involved: a PSRAM write costs an
//  arbitration round trip per byte, and the bounce path measured 150 KB/s
//  against the 176.4 two full-rate lanes need. A block RAM write has no
//  handshake at all. See docs/t9-rework.md.
wire        STR_LANE;
wire  [9:0] STR_OFF;
wire [15:0] STR_DATA;
wire [23:0] STR_WR0, STR_WR1, STR_RD0, STR_RD1;
wire        STR_RSTWR, STR_RSTLANE;

wire        STR_SET, STR_WR;
wire [11:0] STR_ADDR;
wire  [7:0] STR_WDATA;

//  Decodes $d4-$d6 and $d8-$d9 beside mcu_cmd's casex rather than inside it:
//  that block carries every stock command the firmware depends on, and this
//  keeps the stream work out of it entirely.
hx_stream_cmd stream_cmd (
  .clk(CLK2),
  .rst(1'b0),
  .cmd_ready(spi_cmd_ready),
  .param_ready(spi_param_ready),
  .cmd_data(spi_cmd_data),
  .param_data(spi_param_data),
  .spi_byte_cnt(spi_byte_cnt),
  .set_addr(STR_SET),
  .addr(STR_ADDR),
  .wr(STR_WR),
  .wdata(STR_WDATA),
  .rst_wr(STR_RSTWR),
  .rst_lane(STR_RSTLANE),
  .rdpos0(STR_RD0),
  .rdpos1(STR_RD1),
  .wrpos0(STR_WR0),
  .wrpos1(STR_WR1),
  .dout(STR_DOUT),
  .dout_en(STR_DOUT_EN)
);

hx_stream_buf stream_buf (
  .clk(CLK2),
  .rst(1'b0),
  .mcu_set_addr(STR_SET),
  .mcu_addr(STR_ADDR),
  .mcu_wr(STR_WR),
  .mcu_data(STR_WDATA),
  .f_lane(STR_LANE),
  .f_off(STR_OFF),
  .f_data(STR_DATA),
  .mcu_rst_wr(STR_RSTWR),
  .mcu_rst_lane(STR_RSTLANE),
  .wr_pos0(STR_WR0),
  .wr_pos1(STR_WR1)
);

hx_audio #(.N(16), .CHW(4)) audio (
  .clk(CLK2),
  .addr_q(ADDR_q),
  .wr_end(SNES_WR_end),
  .din(SNES_DATA),
  .areg_hit(AREG_HIT),
  .dout(aud_dout),
  .yield(SYS_YIELD),
  .snes_dead(SNES_DEADr),
  .psram_req(FILL_REQ),
  .psram_we(FILL_WE),
  .psram_addr(FILL_ADDR),
  .psram_wdata(FILL_WDATA),
  .psram_rdata(FILL_RDATA),
  .psram_ack(FILL_ACK),
  .str_lane(STR_LANE),
  .str_off(STR_OFF),
  .str_data(STR_DATA),
  .str_wrpos0(STR_WR0),
  .str_wrpos1(STR_WR1),
  .str_rdpos0(STR_RD0),
  .str_rdpos1(STR_RD1),
  .sample_req(SAMPLE_REQ),
  .mix_en(MIX_EN),
  .mix_l(MIX_L),
  .mix_r(MIX_R)
);

endmodule
