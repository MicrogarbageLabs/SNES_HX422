`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_gen.v -- the 3D core's frame records, step 2 (docs/3d-core.md):
//  a test pattern written into the player's ring on the second bus, frame
//  after frame, while the ring has room; the renderer takes its place stage
//  by stage. The specification is emu/r3d_pattern.h (r3p_byte), byte for
//  byte; tb/hx_3d_gen_tb.v checks the second bus against it.
//
//  Frame n goes to slot n mod nring, at base + slot x 38,400; its 34,816
//  bytes in the player's order (S0 V1 S1 V2 V0 and the palette). A frame
//  starts while n - used < nring (16-bit counts: `used` is what the SNES's
//  player reports it has finished with), and `written` counts the frames
//  complete. `on` low stops at once and starts over from frame 0.
//
//  Each byte takes a 6-clock pipeline (the screen tile, its row by a
//  multiply, its column, the band, the colour) and then a write: ~13 clocks,
//  ~4.7 ms a frame at 96 MHz against the 50 ms the player takes one in.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_gen (
  input             clk,
  input             on,
  input      [18:0] base,
  input       [7:0] nring,
  input      [15:0] used,
  output reg [15:0] written = 16'd0,

  output reg        b2_req = 1'b0,
  output reg [18:0] b2_addr = 19'd0,
  output reg  [7:0] b2_wdata = 8'd0,
  input             b2_ack
);

  localparam [15:0] REC  = 16'd34816;
  localparam [18:0] SLOT = 19'd38400;

  localparam S_IDLE = 3'd0, S_PIPE = 3'd1, S_WRITE = 3'd2, S_DONE = 3'd3;
  reg [2:0]  st = S_IDLE;
  reg [15:0] n = 16'd0;                  // the frame being written
  reg [3:0]  ph = 4'd0;                  // n mod 14
  reg [7:0]  slot = 8'd0;
  reg [18:0] slot_a = 19'd0;
  reg [15:0] b = 16'd0;                  // the byte
  reg [2:0]  stage = 3'd0;

  // ---- the pipeline's registers ----
  reg        p0_pal, p0_bg1;
  reg [9:0]  p0_k;                       // the tile in its run (0-511, or a shared 0-207)
  reg        p0_shared;
  reg [4:0]  p0_j;
  reg [7:0]  p0_palb;                    // the palette's byte
  reg [9:0]  p1_p;                       // the screen tile
  reg [21:0] p2_prod;                    // p x 2185
  reg [4:0]  p3_y, p3_x;
  reg [6:0]  p4_s;                       // x + y + n mod 14
  reg        p4_bit, p4_top;
  reg [3:0]  p5_c;                       // the colour
  reg [7:0]  p6_byte;

  wire par = n[0];

  // the palette: colours 32-47 PAL, 8-11 the light, every other colour 0 (r3d_pattern.h)
  function [15:0] pal(input [6:0] ci);
    case (ci)
      7'd33: pal = 16'h001F; 7'd34: pal = 16'h015F; 7'd35: pal = 16'h02BF; 7'd36: pal = 16'h03FF;
      7'd37: pal = 16'h03F5; 7'd38: pal = 16'h03EA; 7'd39: pal = 16'h03E0; 7'd40: pal = 16'h2BE0;
      7'd41: pal = 16'h57E0; 7'd42: pal = 16'h7FE0; 7'd43: pal = 16'h7EA0; 7'd44: pal = 16'h7D40;
      7'd45: pal = 16'h7C1F; 7'd46: pal = 16'h500F; 7'd47: pal = 16'h7FFF;
      7'd9:  pal = 16'h0842; 7'd10: pal = 16'h1084; 7'd11: pal = 16'h18C6;
      default: pal = 16'h0000;
    endcase
  endfunction

  wire [15:0] b4 = b - 16'd4096, b12 = b - 16'd12288, b16 = b - 16'd16384, b24 = b - 16'd24576,
              b31 = b - 16'd31232, b34 = b - 16'd34560;
  wire [15:0] pv = pal(b34[7:1]);

  always @(posedge clk) begin
    b2_req <= b2_req & ~b2_ack;
    if (!on) begin
      st <= S_IDLE; n <= 16'd0; ph <= 4'd0; slot <= 8'd0; slot_a <= base; written <= 16'd0;
      b2_req <= 1'b0;
    end else case (st)
      S_IDLE:
        if ((n - used) < {8'd0, nring} && nring != 8'd0) begin
          b <= 16'd0; stage <= 3'd0; st <= S_PIPE;
        end
      S_PIPE: begin
        stage <= stage + 3'd1;
        case (stage)
          3'd0: begin                                    // the run, the tile, the byte in it
            p0_pal <= b >= 16'd34560;
            p0_palb <= b[0] ? pv[15:8] : pv[7:0];
            p0_shared <= b >= 16'd24576;
            if (b < 16'd4096)       begin p0_bg1 <= 1'b0; p0_k <= {2'd0, b[11:4]};        p0_j <= {1'b0, b[3:0]}; end
            else if (b < 16'd12288) begin p0_bg1 <= 1'b1; p0_k <= {2'd0, b4[12:5]};       p0_j <= b[4:0]; end
            else if (b < 16'd16384) begin p0_bg1 <= 1'b0; p0_k <= {2'd1, b12[11:4]};      p0_j <= {1'b0, b[3:0]}; end
            else if (b < 16'd24576) begin p0_bg1 <= 1'b1; p0_k <= {2'd1, b16[12:5]};      p0_j <= b[4:0]; end
            else if (b < 16'd31232) begin p0_bg1 <= 1'b1; p0_k <= {2'd0, b24[12:5]};      p0_j <= b[4:0]; end
            else                    begin p0_bg1 <= 1'b0; p0_k <= {2'd0, b31[11:4]};      p0_j <= {1'b0, b[3:0]}; end
          end
          3'd1:                                          // the screen tile
            p1_p <= p0_shared ? (par ? p0_k : p0_k + 10'd512) : (par ? p0_k + 10'd208 : p0_k);
          3'd2: p2_prod <= p1_p * 12'd2185;              // its row, x 65536
          3'd3: begin                                    // the row and the column
            p3_y <= p2_prod[20:16];
            p3_x <= p1_p - ({p2_prod[20:16], 5'd0} - {4'd0, p2_prod[20:16], 1'b0});   // p - 30 y
          end
          3'd4: begin
            p4_s <= {2'd0, p3_x} + {2'd0, p3_y} + {3'd0, ph};
            p4_top <= (p3_y == 5'd0) && (p3_x < 5'd16);
            p4_bit <= n[p3_x[3:0]];
          end
          3'd5: begin                                    // 1 + s mod 14 (s <= 65), or the counter
            if (p4_top) p5_c <= p4_bit ? 4'd15 : 4'd1;
            else begin : md
              reg [6:0] t;
              t = p4_s;
              if (t >= 7'd56) t = t - 7'd56;
              if (t >= 7'd28) t = t - 7'd28;
              if (t >= 7'd14) t = t - 7'd14;
              p5_c <= t[3:0] + 4'd1;
            end
          end
          default: begin                                 // the byte, and its write
            if (p0_pal) p6_byte = p0_palb;
            else if (!p0_bg1) p6_byte = p0_j[0] ? 8'hFF : 8'h00;
            else p6_byte = p5_c[{p0_j[4], p0_j[0]}] ? 8'hFF : 8'h00;
            b2_wdata <= p6_byte;
            b2_addr  <= slot_a + {3'd0, b};
            b2_req   <= 1'b1;
            st <= S_WRITE;
          end
        endcase
      end
      S_WRITE:
        if (b2_ack) begin
          if (b == REC - 16'd1) st <= S_DONE;
          else begin b <= b + 16'd1; stage <= 3'd0; st <= S_PIPE; end
        end
      S_DONE: begin                                      // the frame complete: count it, the next slot
        n <= n + 16'd1;
        written <= n + 16'd1;
        ph <= (ph == 4'd13) ? 4'd0 : ph + 4'd1;
        if (slot + 8'd1 == nring) begin slot <= 8'd0; slot_a <= base; end
        else begin slot <= slot + 8'd1; slot_a <= slot_a + SLOT; end
        st <= S_IDLE;
      end
      default: st <= S_IDLE;
    endcase
  end

endmodule
