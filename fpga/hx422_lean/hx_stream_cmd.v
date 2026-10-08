`timescale 1 ns / 1 ns
// ============================================================
//  hx_stream_cmd.v — SPI commands for the stream lanes (T9 step 2).
//
//  Watches the same cmd_ready/param_ready/byte_cnt stream mcu_cmd.v does
//  and decodes its own opcodes beside it. Deliberately NOT a new arm of
//  mcu_cmd's casex: that block carries every stock command the firmware
//  depends on, and a separate module keeps this work out of it entirely.
//  The read path is muxed in main.v, so mcu_cmd is untouched.
//
//    $d4  STREAM_ADDR   set the byte address: lo, then hi (0..4095)
//    $d5  STREAM_DATA   one byte at the address, then auto-increment
//    $d6  STREAM_BURST  every byte from the third on, same auto-increment
//    $d8  STREAM_RDPOS  lane 0's read position, three bytes
//    $d9                lane 1
//
//  Why a burst form exists at all: a plain per-byte write is select, cmd,
//  data, dummy, deselect, so a payload byte costs three SPI bytes. The
//  burst sets its address once and then sends nothing but data, which at
//  42 MHz is ~5 MB/s against the 176.4 KB/s two full-rate lanes need. It
//  stops being a nicety once the drain runs from SysTick: three lanes is
//  2,646 bytes a 10 ms tick, which byte-at-a-time is 3 ms of interrupt --
//  30% of the CPU -- against 0.53 ms as one DMA burst.
//
//  The address auto-increments on every write in both forms, which is what
//  makes the hardware the write pointer and deletes the old relay.
//
//  byte_cnt convention, from spi.v: it resets with CS and counts bytes
//  received, so when a parameter is handled it reads (index + 1) -- the
//  first parameter is 2. The same convention mcu_cmd.v's $d0 uses.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_stream_cmd (
  input             clk,
  input             rst,

  // ---- the SPI command stream, shared with mcu_cmd ------------------
  input             cmd_ready,
  input             param_ready,
  input      [7:0]  cmd_data,
  input      [7:0]  param_data,
  input      [31:0] spi_byte_cnt,

  // ---- to hx_stream_buf --------------------------------------------
  output reg        rst_wr,
  output reg        rst_lane,
  output reg        set_addr,
  output reg [11:0] addr,
  output reg        wr,
  output reg [7:0]  wdata,

  // ---- each lane's read position, from the filler -------------------
  //  Step 3 connects these. Until then main.v ties them low and the
  //  command reads zero, which is the honest answer: nothing is reading
  //  the lanes yet.
  input      [23:0] rdpos0,
  input      [23:0] rdpos1,

  // ---- each lane's write position, from hx_stream_buf ---------------
  //  What the FPGA has actually COMMITTED, as against what the ARM
  //  believes it sent. Four cart runs were spent inferring this number
  //  from f_hungry and the queue pointers and it is the only value in the
  //  path that was never measured, so it is worth a read opcode of its
  //  own: a gap between this and the ARM's lane_wr means writes are not
  //  landing, and no gap means the filler's own comparison is at fault.
  input      [23:0] wrpos0,
  input      [23:0] wrpos1,

  // ---- back to SPI, muxed over mcu_cmd in main.v --------------------
  output     [7:0]  dout,
  output            dout_en
);

  reg [7:0] addr_lo = 8'd0;
  reg [7:0] dout_r  = 8'd0;

  assign dout    = dout_r;
  //  Only claim MISO for the three read opcodes, so every other command
  //  on the bus still answers from mcu_cmd exactly as before.
  assign dout_en = (cmd_data == 8'hd8) | (cmd_data == 8'hd9)
                 | (cmd_data == 8'hda) | (cmd_data == 8'hdb);

  wire [23:0] rdsel = (cmd_data == 8'hd8) ? rdpos0
                    : (cmd_data == 8'hd9) ? rdpos1
                    : (cmd_data == 8'hda) ? wrpos0
                                          : wrpos1;

  always @(posedge clk) begin
    //  One-cycle strobes, cleared at the top the way mcu_cmd.v does it so
    //  a write is a pulse and not a level.
    set_addr <= 1'b0;
    wr       <= 1'b0;
    rst_wr   <= 1'b0;

    if (rst) begin
      addr    <= 12'd0;
      addr_lo <= 8'd0;
    end else if (param_ready) begin
      case (cmd_data)

        8'hd4:                                   // STREAM_ADDR
          case (spi_byte_cnt)
            32'h2: addr_lo <= param_data;
            32'h3: begin
              //  Both halves land together, so the buffer never sees a
              //  half-updated address. 12 bits: {lane, sample[9:0], byte}
              //  -- anything above 4,095 is not an address.
              addr     <= {param_data[3:0], addr_lo};
              set_addr <= 1'b1;
            end
            default: ;
          endcase

        8'hdc:                                   // STREAM_RSTWR
          //  One parameter, the lane. Zeroes that lane's write pointer so a
          //  reopened lane starts from the same origin as the ARM's lane_wr
          //  and the filler's f_off, both of which restart at zero
          //  themselves. The read position needs no command: it follows
          //  f_off, which the trigger resets, and the F_DEC clamp publishes
          //  it on the filler's next visit.
          if (spi_byte_cnt == 32'h2) begin
            rst_lane <= param_data[0];
            rst_wr   <= 1'b1;
          end

        8'hd5:                                   // STREAM_DATA
          if (spi_byte_cnt == 32'h2) begin
            wdata <= param_data;
            wr    <= 1'b1;
          end

        8'hd6:                                   // STREAM_BURST
          //  No byte count to match: from the first parameter onward
          //  every byte is payload, which is what lets one CS carry a
          //  whole DMA burst.
          if (spi_byte_cnt >= 32'h2) begin
            wdata <= param_data;
            wr    <= 1'b1;
          end

        default: ;
      endcase
    end
  end

  //  The read value has to be in place before the ARM clocks the byte out,
  //  so it is loaded on the edge that received the previous one -- the
  //  same shape as mcu_cmd.v's $f2.
  always @(posedge clk) begin
    if (cmd_ready | param_ready) begin
      case (spi_byte_cnt)
        32'h0, 32'h1: dout_r <= rdsel[7:0];
        32'h2:        dout_r <= rdsel[15:8];
        32'h3:        dout_r <= rdsel[23:16];
        default:      ;
      endcase
    end
  end

endmodule
