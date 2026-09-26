`timescale 1 ns / 1 ns
// ============================================================
//  hx_engine.v — HX-422 copy engine, scratch and staging (T5).
//
//  Three things the game gets, all in fabric rather than PSRAM, so they
//  keep working while PSRAM belongs to someone else:
//
//    $3400-$3BFF  scratch, 2 KB. The 65816 reads and writes it at any
//                 time; the engine can use it as a source or destination.
//    $30:6000-7FFF  staging, 8 KB. Same, and it is where /ROMSEL is high,
//                 so the vblank handler's DMA can read it into VRAM in
//                 the middle of a release.
//    $3C10-$3C1B  the copy engine's registers.
//
//  Engine registers:
//    +0..2  source byte address       (PSRAM address, or offset in a block)
//    +3..5  destination byte address
//    +6..7  length in bytes
//    +8     spaces: bits 1:0 source, bits 3:2 destination
//             0 = PSRAM, 1 = scratch, 2 = staging
//    +9     fill byte
//    +A     command, write to start: 1 = copy, 2 = fill
//    +B     status, read: bit 0 = busy
//
//  PSRAM is read and written a 16-bit word at a time, so a PSRAM address
//  or a length is rounded down to even. Scratch and staging are bytes.
//
//  The engine takes the PSRAM bus for as long as it runs, exactly as the
//  SD DMA does, so a game runs it inside a release. Sharing the bus with
//  a running 65816 is T6's job.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_engine (
  input             clk,

  // ---- SNES bus ----
  input      [23:0] addr_q,
  input      [15:0] addr_low,     // SNES_ADDR[15:0]: BRAM addressing
  input             rd_start,
  input             wr_end,
  input       [7:0] din,
  output            scratch_hit,
  output            stage_hit,
  output            ereg_hit,
  output reg  [7:0] dout,

  // ---- PSRAM, granted by main.v ----
  output reg        psram_req,    // held until ack
  output reg        psram_we,
  output reg [23:0] psram_addr,   // byte address, bit 0 always 0
  output reg [15:0] psram_wdata,
  input      [15:0] psram_rdata,
  input             psram_ack,
  input             psram_abort,   // an access the SD DMA interrupted
  output            busy
);

  localparam SP_PSRAM = 2'd0, SP_SCRATCH = 2'd1, SP_STAGE = 2'd2;

  // ---- decode ------------------------------------------------------------
  wire sysbank = ~addr_q[22];
  // scratch $3400-$3BFF: two 1 KB halves, so the offset is just bit 10 flipped
  assign scratch_hit = sysbank & ((addr_q[15:10] == 6'b001101)     // $3400-$37FF
                               |  (addr_q[15:10] == 6'b001110));   // $3800-$3BFF
  // Staging, 16 KB: $30:6000-7FFF and $31:6000-7FFF (and their A22 mirrors).
  // 8 KB per bank because a single DMA cannot cross a bank boundary, so a
  // bank is the natural unit for one armed channel. The staging OFFSET is
  // {bank bit, address}, which keeps it one flat space for the engine and
  // lets a game lay it out in VRAM order across the pair.
  assign stage_hit   = sysbank & (addr_q[21:17] == 5'b11000)        // $30 or $31
                               & (addr_q[15:13] == 3'b011);
  assign ereg_hit    = sysbank & (addr_q[15:4]  == 12'h3C1);       // $3C10-$3C1F

  wire [10:0] scratch_a_snes = {~addr_low[10], addr_low[9:0]};
  wire [13:0] stage_a_snes   = {addr_q[16], addr_low[12:0]};

  // ---- registers ----------------------------------------------------------
  reg [23:0] r_src = 0, r_dst = 0;
  reg [15:0] r_len = 0;
  reg  [7:0] r_spaces = 0, r_fill = 0;
  wire [1:0] src_space = r_spaces[1:0];
  wire [1:0] dst_space = r_spaces[3:2];

  // ---- engine state -------------------------------------------------------
  // A block RAM read shows up a cycle after its address, so a two-byte
  // read walks four states: address, address+1, take, take.
  localparam ST_IDLE = 3'd0, ST_RD   = 3'd1, ST_RD1 = 3'd2, ST_RD2 = 3'd3,
             ST_RD3  = 3'd4, ST_WR   = 3'd5, ST_WR_B = 3'd6, ST_STEP = 3'd7;
  reg  [2:0] st = ST_IDLE;
  reg [23:0] cur_src, cur_dst;
  reg [16:0] rem;
  // Bring-up counters, readable at $3C1C..$3C1F: how many PSRAM accesses
  // the engine has completed and how many the SD DMA interrupted. With
  // these a test can tell "the engine never ran" from "it ran and the bus
  // misbehaved", which no amount of staring at a frozen screen can.
  reg [15:0] acc_count = 16'd0;
  reg [15:0] abort_count = 16'd0;
  reg [15:0] word;
  reg        is_fill;
  assign busy = (st != ST_IDLE);

  // ---- block RAM: port A the SNES, port B the engine ----------------------
  reg [7:0] scratch [0:2047];
  reg [7:0] stage   [0:16383];
  reg [7:0] scratch_q_snes, stage_q_snes, scratch_q_eng, stage_q_eng;

  reg        eng_we;
  reg        eng_sel_stage;       // which block the engine is addressing
  reg [13:0] eng_a;
  reg  [7:0] eng_d;

  // One always block per port, which is what infers a true dual-port M9K.
  // Writing both ports from a single block makes Quartus duplicate the
  // whole RAM instead (22 M9K rather than 12, measured).
  always @(posedge clk) begin                       // scratch, SNES port
    if (wr_end & scratch_hit) scratch[scratch_a_snes] <= din;
    scratch_q_snes <= scratch[scratch_a_snes];
  end
  always @(posedge clk) begin                       // scratch, engine port
    if (eng_we & ~eng_sel_stage) scratch[eng_a[10:0]] <= eng_d;
    scratch_q_eng <= scratch[eng_a[10:0]];
  end
  always @(posedge clk) begin                       // staging, SNES port
    if (wr_end & stage_hit) stage[stage_a_snes] <= din;
    stage_q_snes <= stage[stage_a_snes];
  end
  always @(posedge clk) begin                       // staging, engine port
    if (eng_we & eng_sel_stage) stage[eng_a] <= eng_d;
    stage_q_eng <= stage[eng_a];
  end

  // ---- register writes and the engine ------------------------------------
  wire reg_wr = wr_end & ereg_hit;
  wire [3:0] reg_a = addr_q[3:0];

  always @(posedge clk) begin
    eng_we <= 1'b0;
    if (psram_ack)   acc_count   <= acc_count + 16'd1;
    if (psram_abort) abort_count <= abort_count + 16'd1;

    if (reg_wr & ~busy) begin
      case (reg_a)
        4'h0: r_src[7:0]    <= din;
        4'h1: r_src[15:8]   <= din;
        4'h2: r_src[23:16]  <= din;
        4'h3: r_dst[7:0]    <= din;
        4'h4: r_dst[15:8]   <= din;
        4'h5: r_dst[23:16]  <= din;
        4'h6: r_len[7:0]    <= din;
        4'h7: r_len[15:8]   <= din;
        4'h8: r_spaces      <= din;
        4'h9: r_fill        <= din;
        default: ;
      endcase
    end

    case (st)
      ST_IDLE: begin
        psram_req <= 1'b0;
        if (reg_wr & (reg_a == 4'hA) & (din[1:0] != 2'b00) & (r_len != 16'd0)) begin
          cur_src <= {r_src[23:1], 1'b0};
          cur_dst <= {r_dst[23:1], 1'b0};
          rem     <= {1'b0, r_len[15:1], 1'b0};      // whole words only
          is_fill <= din[1];
          word    <= {r_fill, r_fill};
          st      <= din[1] ? ST_WR : ST_RD;
        end
      end

      // ---- read two bytes from the source ----
      ST_RD: begin
        if (src_space == SP_PSRAM) begin
          psram_req  <= 1'b1;
          psram_we   <= 1'b0;
          psram_addr <= cur_src;
          if (psram_ack) begin
            psram_req <= 1'b0;
            word      <= psram_rdata;
            st        <= ST_WR;
          end
        end else begin
          eng_sel_stage <= (src_space == SP_STAGE);
          eng_a         <= cur_src[13:0];
          st            <= ST_RD1;
        end
      end
      ST_RD1: begin
        eng_a <= cur_src[13:0] + 14'd1;
        st    <= ST_RD2;
      end
      ST_RD2: begin                                  // byte at cur_src
        word[7:0] <= eng_sel_stage ? stage_q_eng : scratch_q_eng;
        st        <= ST_RD3;
      end
      ST_RD3: begin                                  // byte at cur_src + 1
        word[15:8] <= eng_sel_stage ? stage_q_eng : scratch_q_eng;
        st         <= ST_WR;
      end

      // ---- write them to the destination ----
      ST_WR: begin
        if (dst_space == SP_PSRAM) begin
          psram_req   <= 1'b1;
          psram_we    <= 1'b1;
          psram_addr  <= cur_dst;
          psram_wdata <= word;
          if (psram_ack) begin
            psram_req <= 1'b0;
            psram_we  <= 1'b0;
            st        <= ST_STEP;
          end
        end else begin
          eng_sel_stage <= (dst_space == SP_STAGE);
          eng_a         <= cur_dst[13:0];
          eng_d         <= word[7:0];
          eng_we        <= 1'b1;
          st            <= ST_WR_B;
        end
      end
      ST_WR_B: begin
        eng_a  <= cur_dst[13:0] + 14'd1;
        eng_d  <= word[15:8];
        eng_we <= 1'b1;
        st     <= ST_STEP;
      end

      ST_STEP: begin
        cur_src <= cur_src + 24'd2;
        cur_dst <= cur_dst + 24'd2;
        rem     <= rem - 17'd2;
        if (rem <= 17'd2) st <= ST_IDLE;
        else              st <= is_fill ? ST_WR : ST_RD;
      end

      default: st <= ST_IDLE;
    endcase
  end

  // ---- read data ----------------------------------------------------------
  always @* begin
    if (ereg_hit) begin
      case (reg_a)
        4'h0: dout = r_src[7:0];
        4'h1: dout = r_src[15:8];
        4'h2: dout = r_src[23:16];
        4'h3: dout = r_dst[7:0];
        4'h4: dout = r_dst[15:8];
        4'h5: dout = r_dst[23:16];
        4'h6: dout = r_len[7:0];
        4'h7: dout = r_len[15:8];
        4'h8: dout = r_spaces;
        4'h9: dout = r_fill;
        4'hB: dout = {7'd0, busy};
        4'hC: dout = acc_count[7:0];
        4'hD: dout = acc_count[15:8];
        4'hE: dout = abort_count[7:0];
        4'hF: dout = abort_count[15:8];
        default: dout = 8'h00;
      endcase
    end else if (stage_hit) begin
      dout = stage_q_snes;
    end else begin
      dout = scratch_q_snes;
    end
  end

endmodule
