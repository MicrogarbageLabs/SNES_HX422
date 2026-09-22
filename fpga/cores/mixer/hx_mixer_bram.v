// ============================================================
//  hx_mixer_bram.v -- HX-422 mixer: HX-421's hx_mixer_seq with channel state
//  in block RAM, so the channel count is a parameter (default 16)
//
//  Same ports and the same verified datapath (hx_produce: interp -> vol ->
//  pan; 3-stage finalize), same render/prime semantics, same latency-tolerant
//  read port. What changes is where the per-channel context lives. HX-421
//  kept ~260 bits per channel in register arrays (most of its ~2,900
//  registers at 8 channels); here:
//
//    config RAM   {ch, field} -> 32-bit word: 0 step_lo, 1 step_hi, 3 vol,
//                 4 pan_l, 5 pan_r, 6 loop_len. Written only by cfg_*.
//    flags        cubic/active/muted/loop stay in registers with reset, so
//                 every channel powers up inactive and needs no RAM sweep.
//                 Write a channel's parameters before activating it.
//    state RAM    {ch, idx} -> 0 phase, 1 src_pos, 2 {tap1,tap0},
//                 3 {tap3,tap2}. Read and written only by the sequencer.
//    pos RAM      src_pos per channel, written on store, read on its own
//                 port (pos_sel -> pos_out, one cycle later) for the queue
//                 filler / drain pointer, never competing with the mixer.
//
//  The LOAD-CONTEXT structure HX-421 introduced for timing carries over:
//  S_LOAD now streams 8 words out of the two RAMs into the flat working
//  registers (RAM output -> register only), and S_STORE writes 4 words back.
//  That is 12 extra cycles per channel; 16 channels still fit easily in the
//  2,177 cycles of a 44.1 kHz sample at 96 MHz.
//
//  Public domain (CC0). No warranty.
// ============================================================

`default_nettype none

module hx_mixer_bram #(
    parameter integer N = 16,          // must be 2**CHW
    parameter integer CHW = 4
) (
    input  wire        clk,
    input  wire        rst,

    input  wire        cfg_we,
    input  wire [CHW-1:0] cfg_ch,
    input  wire [2:0]  cfg_field,      // 0 step_lo,1 step_hi,2 flags,3 vol,4 panl,5 panr,6 loop_len
    input  wire [31:0] cfg_data,

    input  wire [N-1:0] ch_mute,       // external per-channel mute (OR'd with the muted flag)

    input  wire [3:0]  headroom_bits,
    input  wire [3:0]  out_shift,
    input  wire signed [31:0] out_offset,
    input  wire signed [31:0] out_min,
    input  wire signed [31:0] out_max,

    input  wire        start,
    input  wire        render,

    output wire        rd_req,
    output wire [CHW-1:0] rd_ch,
    output wire [31:0] rd_addr,
    input  wire        rd_ack,
    input  wire signed [15:0] rd_data,

    output reg  signed [31:0] out_l,
    output reg  signed [31:0] out_r,
    output reg         out_valid,
    output wire        busy,

    input  wire [CHW-1:0] pos_sel,
    output reg  [23:0] pos_out         // src_pos of pos_sel, valid one cycle later
);
    localparam signed [15:0] Q15_ONE = 16'sd32767;

    // ---- sequencer state ----
    localparam S_IDLE=4'd0, S_LOAD=4'd1, S_DISP=4'd2, S_PWAIT=4'd3,
               S_ISSUE=4'd4, S_WAIT=4'd5, S_STORE=4'd6,
               S_FINAL=4'd7, S_FINAL2=4'd8, S_FINAL3=4'd9;
    reg [3:0]  state;
    reg        mode_prime;
    reg [CHW:0] ci;
    reg signed [31:0] acc_l, acc_r;
    reg [2:0]  k;
    reg [2:0]  lc;                     // S_LOAD word counter (0..7)
    reg [1:0]  sc;                     // S_STORE word counter (0..3)

    wire [CHW-1:0] cur = ci[CHW-1:0];
    assign rd_ch = cur;
    assign busy  = (state != S_IDLE);

    // ---- flat WORKING registers for the channel being processed ----
    reg  [31:0] w_phase;
    reg  [23:0] w_src_pos, w_loop_len;
    reg  signed [15:0] w_tap0, w_tap1, w_tap2, w_tap3, w_vol, w_panl, w_panr;
    reg  [63:0] w_step;
    reg         w_cubic, w_active, w_muted, w_loopf;

    reg [N-1:0] f_prime;                  // per-channel prime request (flag bit 4)
    wire prime_now = (state == S_DISP) & w_active & (mode_prime | f_prime[cur]);

    // ---- flags: registers with reset (all channels inactive) ----
    //  Flag bit 4 primes ONE channel. `start` primes every active channel at
    //  once, which is right at boot but wrong for starting a single voice
    //  under a game: it would rewind the music too. A channel that asks for
    //  it primes on its next visit and clears the request there.
    reg [N-1:0] f_cubic, f_active, f_muted, f_loop;
    always @(posedge clk) begin
        if (rst) begin
            f_cubic <= 0; f_active <= 0; f_muted <= 0; f_loop <= 0; f_prime <= 0;
        end else begin
            if (prime_now) f_prime[cur] <= 1'b0;
            if (cfg_we && cfg_field == 3'd2) begin
                f_cubic[cfg_ch]  <= cfg_data[0];
                f_active[cfg_ch] <= cfg_data[1];
                f_muted[cfg_ch]  <= cfg_data[2];
                f_loop[cfg_ch]   <= cfg_data[3];
                f_prime[cfg_ch]  <= cfg_data[4];
            end
        end
    end

    // ---- config RAM ----
    reg  [31:0] cfg_ram [0:N*8-1];
    reg  [31:0] cfg_q;
    wire [CHW+2:0] cfg_raddr = {cur, lc};
    integer ii;
    initial for (ii = 0; ii < N*8; ii = ii + 1)      // power-up defaults, as HX-421's reset
        cfg_ram[ii] = (ii[2:0] == 3'd3 || ii[2:0] == 3'd4 || ii[2:0] == 3'd5) ? 32'd32767
                    : (ii[2:0] == 3'd6) ? 32'd1 : 32'd0;
    always @(posedge clk) begin
        if (cfg_we && cfg_field != 3'd2) cfg_ram[{cfg_ch, cfg_field}] <= cfg_data;
        cfg_q <= cfg_ram[cfg_raddr];
    end

    // ---- state RAM ----
    reg  [31:0] st_ram [0:N*4-1];
    reg  [31:0] st_q;
    wire [CHW+1:0] st_raddr = {cur, lc[1:0]};
    wire        st_we    = (state == S_STORE);
    wire [CHW+1:0] st_waddr = {cur, sc};
    wire [31:0] st_wdata = (sc == 2'd0) ? w_phase
                         : (sc == 2'd1) ? {8'd0, w_src_pos}
                         : (sc == 2'd2) ? {w_tap1, w_tap0}
                         :                {w_tap3, w_tap2};
    initial for (ii = 0; ii < N*4; ii = ii + 1) st_ram[ii] = 32'd0;
    always @(posedge clk) begin
        if (st_we) st_ram[st_waddr] <= st_wdata;
        st_q <= st_ram[st_raddr];
    end

    // ---- pos RAM (drain pointer for the queue filler) ----
    reg  [23:0] pos_ram [0:N-1];
    initial for (ii = 0; ii < N; ii = ii + 1) pos_ram[ii] = 24'd0;
    always @(posedge clk) begin
        if (st_we && sc == 2'd0) pos_ram[cur] <= w_src_pos;
        pos_out <= pos_ram[pos_sel];
    end

    // ---- compute wires, all on the flat working regs (no channel mux) ----
    wire [2:0]  w_ntaps = w_cubic ? 3'd4 : 3'd2;
    wire [1:0]  w_curidx = w_cubic ? 2'd1 : 2'd0;
    wire [32:0] w_frac_sum  = {1'b0, w_phase} + {1'b0, w_step[31:0]};
    wire [31:0] w_nadv_full = w_step[63:32] + {31'd0, w_frac_sum[32]};
    wire [2:0]  w_nadv = (w_nadv_full >= {29'd0, w_ntaps}) ? w_ntaps : w_nadv_full[2:0];
    wire [23:0] w_nsp = (w_loopf && (w_src_pos + 24'd1 >= w_loop_len))
                        ? (w_src_pos + 24'd1 - w_loop_len) : (w_src_pos + 24'd1);

    // Combinational read request, held through S_WAIT and dropped the cycle
    // rd_ack arrives (never a one-cycle pulse) -- unchanged from HX-421.
    assign rd_req  = (state == S_WAIT) && !rd_ack;
    assign rd_addr = {8'd0, w_src_pos};

    reg  prod_load;
    wire signed [15:0] pr_samp_l, pr_samp_r;
    wire        pr_dvalid;
    hx_produce u_prod (
        .clk(clk), .load(prod_load),
        .p0(w_tap0), .p1(w_tap1), .p2(w_tap2), .p3(w_tap3),
        .frac(w_phase), .cubic(w_cubic),
        .vol(w_vol), .pan_l(w_panl), .pan_r(w_panr),
        .samp_l(pr_samp_l), .samp_r(pr_samp_r), .dvalid(pr_dvalid)
    );

    reg signed [31:0] fin1_l, fin1_r, fin2_l, fin2_r;
    function signed [31:0] fin_sat; input signed [31:0] v0;
        fin_sat = (v0 > 32767) ? 32'sd32767 : (v0 < -32768) ? -32'sd32768 : v0;
    endfunction
    function signed [31:0] fin_clamp; input signed [31:0] v2;
        fin_clamp = (v2 > out_max) ? out_max : (v2 < out_min) ? out_min : v2;
    endfunction

    always @(posedge clk) begin
        out_valid <= 1'b0;
        prod_load <= 1'b0;
        if (rst) begin
            state <= S_IDLE; ci <= 0; acc_l <= 0; acc_r <= 0; k <= 0; lc <= 0; sc <= 0;
        end else begin
            case (state)
                S_IDLE: begin
                    if (start)       begin mode_prime<=1'b1; ci<=0; lc<=0; state<=S_LOAD; end
                    else if (render) begin mode_prime<=1'b0; ci<=0; lc<=0; acc_l<=0; acc_r<=0; state<=S_LOAD; end
                end

                // Stream the channel's context out of the RAMs: the word for
                // address lc arrives the next cycle, so word (lc-1) is latched
                // here. Flags come from registers on the first cycle.
                S_LOAD: begin
                    if (lc == 3'd0) begin
                        w_cubic  <= f_cubic[cur];
                        w_active <= f_active[cur];
                        w_muted  <= f_muted[cur] | ch_mute[cur];
                        w_loopf  <= f_loop[cur];
                    end else begin
                        case (lc - 3'd1)
                            3'd0: w_step[31:0]  <= cfg_q;
                            3'd1: w_step[63:32] <= cfg_q;
                            3'd3: w_vol         <= cfg_q[15:0];
                            3'd4: w_panl        <= cfg_q[15:0];
                            3'd5: w_panr        <= cfg_q[15:0];
                            3'd6: w_loop_len    <= cfg_q[23:0];
                            default: ;
                        endcase
                        case (lc - 3'd1)
                            3'd0: w_phase   <= st_q;
                            3'd1: w_src_pos <= st_q[23:0];
                            3'd2: begin w_tap0 <= st_q[15:0]; w_tap1 <= st_q[31:16]; end
                            3'd3: begin w_tap2 <= st_q[15:0]; w_tap3 <= st_q[31:16]; end
                            default: ;
                        endcase
                    end
                    lc <= lc + 3'd1;
                    if (lc == 3'd7) state <= S_DISP;
                end

                S_DISP: begin
                    if (!w_active) begin
                        state <= S_STORE;   // nothing to do; write back unchanged
                    end else if (mode_prime | f_prime[cur]) begin
                        w_tap0<=0; w_tap1<=0; w_tap2<=0; w_tap3<=0;
                        w_src_pos<=0; w_phase<=0;
                        k <= w_ntaps - {1'b0, w_curidx};   // 3 cubic / 2 linear
                        state <= S_ISSUE;
                    end else begin
                        prod_load <= 1'b1;
                        state <= S_PWAIT;
                    end
                end

                S_PWAIT: begin
                    if (pr_dvalid) begin
                        if (!w_muted) begin
                            acc_l <= acc_l + {{16{pr_samp_l[15]}}, pr_samp_l};
                            acc_r <= acc_r + {{16{pr_samp_r[15]}}, pr_samp_r};
                        end
                        w_phase <= w_frac_sum[31:0];
                        k <= w_nadv;
                        if (w_nadv > 0) state <= S_ISSUE;
                        else begin state <= S_STORE; end
                    end
                end

                S_ISSUE: begin
                    if (k == 0) begin state <= S_STORE; end
                    else        state <= S_WAIT;
                end

                S_WAIT: begin
                    if (rd_ack) begin
                        if (w_cubic) begin
                            w_tap0<=w_tap1; w_tap1<=w_tap2; w_tap2<=w_tap3; w_tap3<=rd_data;
                        end else begin
                            w_tap0<=w_tap1; w_tap1<=rd_data;
                        end
                        w_src_pos <= w_nsp;
                        k <= k - 1;
                        state <= S_ISSUE;
                    end
                end

                // write the working context back: 4 words (st_we/st_waddr/
                // st_wdata follow state and sc). sc is 2 bits and wraps 3 -> 0,
                // so it is always 0 on entry here: no reset in the (long)
                // produce/advance paths that lead to this state.
                S_STORE: begin
                    sc <= sc + 2'd1;
                    if (sc == 2'd3) begin
                        ci <= ci + 1;
                        lc <= 3'd0;
                        if (ci == N-1) state <= mode_prime ? S_IDLE : S_FINAL;
                        else           state <= S_LOAD;
                    end
                end

                S_FINAL: begin
                    fin1_l <= fin_sat(acc_l >>> headroom_bits);
                    fin1_r <= fin_sat(acc_r >>> headroom_bits);
                    state  <= S_FINAL2;
                end
                S_FINAL2: begin
                    fin2_l <= (fin1_l >>> out_shift) + out_offset;
                    fin2_r <= (fin1_r >>> out_shift) + out_offset;
                    state  <= S_FINAL3;
                end
                S_FINAL3: begin
                    out_l <= fin_clamp(fin2_l);
                    out_r <= fin_clamp(fin2_r);
                    out_valid <= 1'b1;
                    state <= S_IDLE;
                end

                default: state <= S_IDLE;
            endcase
        end
    end

endmodule

`default_nettype wire
