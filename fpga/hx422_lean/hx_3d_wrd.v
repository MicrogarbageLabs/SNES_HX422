`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_wrd.v -- the 3D core's world reader (docs/3d-core.md, step 3: the
//  front end in the core): the world's image in PSRAM ("R3W2", tinpack.c) as
//  the front end reads it: a place sought, then fields of 1 to 16 bits taken
//  in turn, the low bit first, as the packer wrote them (emu/r3d_front.h:
//  r3f_get).
//
//  The PSRAM side is the mover's (hx_mover.v): a word an access, in any cycle
//  the MCU isn't using (main.v's slot); the SD DMA seizes the bus (blocked)
//  and the access it interrupted is made again. So the 65816 must be off
//  PSRAM while the reader runs: the overworld's code runs from WRAM (W1, on
//  the cart: 18,000 frames of back-to-back moves under a WRAM loop).
//
//  It holds up to four bytes and one word read ahead, and reads on while
//  there is room, so a run of fields waits for the bus only: a word in
//  CYCLE_LEN + 2 clocks, 16 bits (1.78 a clock at 7: 21 MB/s at 96 MHz). A seek drops what is held and the access
//  under way (a read has no side effects).
//
//  The client:
//    sk, sk_addr   seek: the next field starts at this byte (any address)
//    n             the bits wanted, 1..16
//    ok, q         the field is there: q its n bits, the rest 0
//    take          the field is taken (with ok only)
//    al            on to the next whole byte (nothing if on one); any time
//  sk, take and al are a clock each, one of them at a time.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_wrd #(
  parameter [3:0] CYCLE_LEN = 4'd7
) (
  input             clk,

  // ---- the front end ----
  input             sk,
  input      [23:0] sk_addr,
  input       [4:0] n,
  input             take,
  input             al,
  output            ok,
  output     [15:0] q,

  // ---- PSRAM (as hx_mover's) ----
  input             slot,         // main.v: no MCU access running or pending
  input             blocked,      // the SD DMA has seized the bus
  output reg        active,       // drive the PSRAM address from psram_addr
  output     [23:0] psram_addr,   // byte address, bit 0 always 0
  input      [15:0] rom_data_in   // [15:8] the even byte, [7:0] the odd one
);

  // ---- what is held: bytes b[7:0] first, hcnt of them; bo bits of the first are taken ----
  reg [31:0] b    = 32'd0;
  reg  [2:0] hcnt = 3'd0;
  reg  [2:0] bo   = 3'd0;

  // ---- a word read ahead ----
  reg [15:0] hw   = 16'd0;
  reg        hv   = 1'b0;
  reg        hodd = 1'b0;          // only its odd byte counts (the first word of a seek to an odd byte)

  // ---- the read ----
  reg [22:0] cur  = 23'd0;         // PSRAM word address
  reg        skip = 1'b0;          // the next word read: its even byte is before the place sought
  reg  [3:0] delay = 4'd0;

  initial active = 1'b0;
  assign psram_addr = {cur, 1'b0};

  // ---- the field ----
  wire [5:0]  have = {hcnt, 3'd0} - {3'd0, bo};          // bits held
  assign ok = (have >= {1'b0, n});
  wire [23:0] sh = b[23:0] >> bo;
  wire [15:0] mask = ~(16'hFFFF << n);
  assign q = sh[15:0] & mask;

  wire [4:0]  t  = {2'd0, bo} + n;                       // taken: bo + n, 23 at most
  wire [1:0]  tk = t[4:3];                               // whole bytes done

  wire load = hv & ~take & ~al & (hodd ? (hcnt <= 3'd3) : (hcnt <= 3'd2));

  always @(posedge clk) begin
    // ---- PSRAM: read ahead while the word's place is free ----
    if (~active) begin
      if ((~hv | load) & slot & ~blocked) begin           // (the word's place free, or freed this clock)
        active <= 1'b1;
        delay  <= CYCLE_LEN;
      end
    end else if (blocked) begin
      active <= 1'b0;                                    // the SD DMA took the bus: read it again
    end else if (delay == 4'd0) begin
      active <= 1'b0;
      hw     <= rom_data_in;
      hv     <= 1'b1;
      hodd   <= skip;
      skip   <= 1'b0;
      cur    <= cur + 23'd1;
    end else begin
      delay <= delay - 4'd1;
    end

    // ---- the bytes: a field taken, the next byte, or the word read moved in ----
    if (take) begin
      b    <= b >> {tk, 3'd0};
      hcnt <= hcnt - {1'b0, tk};
      bo   <= t[2:0];
    end else if (al) begin
      if (bo != 3'd0) begin
        b    <= b >> 8;
        hcnt <= hcnt - 3'd1;
        bo   <= 3'd0;
      end
    end else if (load) begin
      hv <= 1'b0;
      if (hodd) begin
        case (hcnt[1:0])
          2'd0: b[7:0]   <= hw[7:0];
          2'd1: b[15:8]  <= hw[7:0];
          2'd2: b[23:16] <= hw[7:0];
          default: b[31:24] <= hw[7:0];
        endcase
        hcnt <= hcnt + 3'd1;
      end else begin
        case (hcnt[1:0])
          2'd0: b[15:0]  <= {hw[7:0], hw[15:8]};
          2'd1: b[23:8]  <= {hw[7:0], hw[15:8]};
          default: b[31:16] <= {hw[7:0], hw[15:8]};
        endcase
        hcnt <= hcnt + 3'd2;
      end
    end

    // ---- a seek: nothing held, the access under way dropped ----
    if (sk) begin
      active <= 1'b0;
      hv     <= 1'b0;
      hcnt   <= 3'd0;
      bo     <= 3'd0;
      cur    <= sk_addr[23:1];
      skip   <= sk_addr[0];
    end
  end

endmodule
