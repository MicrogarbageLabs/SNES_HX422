`timescale 1 ns / 1 ns
// hx_ae_if_tb.v -- the actor engine on the SNES bus (T14 integration): the
// co-sim vectors of fpga/cores/actor/tb (run-cosim.sh build makes them)
// replayed through hx_ae_if's windows and registers, with the real hx_sram2
// arbiter and the timed SRAM model behind it, and a mixer and a copier
// competing for the second bus above the engine.
//
// Per frame: the table written byte by byte through $3400-$3BFF, the
// registers, GO, then status polled until RESULTS READY, with random table
// writes as soon as TAKEN shows (the copy must have it all by then).
// Latched, then every OAM byte through $32:6000 and the results through
// $32:6800 against the golden. Also checked: the table reads back, the
// registers read back, the ready flags clear at GO, the frame counter, and
// the decode edges.
//   +case=N (default 0)  +dir=../../cores/actor/tb/vec
module hx_ae_if_tb;
  reg         clk = 0;
  always #5.208 clk = ~clk;

  reg  [23:0] addr = 24'h000000;
  reg         wr_end = 0;
  reg   [7:0] din = 8'h00;
  wire        hit;
  wire  [7:0] dout;
  integer     fails = 0;

  wire        ae_req, ae_ack;
  wire [18:0] ae_addr;
  wire  [7:0] ae_rdata;

  // -DLEAN: the core's default engine (rev 0.52: no collider, depth sort
  // only), against the vectors in vlean/; the status shows the built-in bits
`ifdef LEAN
  localparam [7:0] FEAT = 8'h00;
  hx_ae_if #(.COLLIDE(0), .MODES(0)) dut (.clk(clk),
`else
  localparam [7:0] FEAT = 8'hC0;
  hx_ae_if dut (.clk(clk),
`endif .addr_q(addr), .addr_lo(addr[16:0]), .wr_end(wr_end), .din(din),
                .hit(hit), .dout(dout),
                .b2_req(ae_req), .b2_addr(ae_addr), .b2_ack(ae_ack), .b2_rdata(ae_rdata));

  // ---- the second bus: the real arbiter, a timed SRAM, and two clients
  // above the engine that ask at random ----
  reg         mx_req = 0, mv_req = 0;
  reg  [18:0] mx_addr = 19'd0, mv_addr = 19'd0;
  reg   [7:0] mv_data = 8'd0;
  wire        mx_ack, mv_ack;
  wire  [7:0] mx_rdata;
  wire [18:0] ram_addr;
  wire  [7:0] ram_dout, dq;
  wire        ram_drive, ram_we_n, ram_oe_n;

  hx_sram2 bus (.clk(clk), .addr_q(24'h000000), .wr_end(1'b0), .din(8'h00),
    .reg_hit(), .dout(),
    .sd_active(1'b0), .sd_addr(19'd0), .sd_data(8'd0), .sd_we_n(1'b1),
    .mw_we(1'b0), .mw_addr(19'd0), .mw_data(8'd0),
    .mx_req(mx_req), .mx_addr(mx_addr), .mx_we(1'b0), .mx_wdata(8'd0), .mx_ack(mx_ack), .mx_rdata(mx_rdata),
    .mv_req(mv_req), .mv_addr(mv_addr), .mv_data(mv_data), .mv_ack(mv_ack),
    .fs_req(1'b0), .fs_addr(19'd0), .fs_ack(), .fs_rdata(),
    .ae_req(ae_req), .ae_addr(ae_addr), .ae_ack(ae_ack), .ae_rdata(ae_rdata), .ae_we(1'b0), .ae_wdata(8'd0),
    .ram_addr(ram_addr), .ram_dout(ram_dout), .ram_drive(ram_drive),
    .ram_we_n(ram_we_n), .ram_oe_n(ram_oe_n), .ram_din(dq));

  sram_model mem (.addr(ram_addr), .we_n(ram_we_n), .oe_n(ram_oe_n),
                  .d_in(ram_dout), .d_drive(ram_drive), .dq(dq));

  reg [15:0] rc = 16'h1234;
  always @(posedge clk) begin
    rc <= rc * 16'd25173 + 16'd13849;
    if (mx_ack) mx_req <= 1'b0;
    else if (~mx_req && rc[9:7] == 3'd3) begin mx_req <= 1'b1; mx_addr <= {rc[14:0], 4'd0}; end
    // the mover (rev 0.38) competes as a WRITER: it writes back the byte
    // already there, so the traffic is real but the engine's data never changes
    if (mv_ack) mv_req <= 1'b0;
    else if (~mv_req && rc[12:10] == 3'd5) begin
      mv_req  <= 1'b1;
      mv_addr <= {rc[3:0], rc[15:1]};
      mv_data <= mem.mem[{rc[3:0], rc[15:1]}];
    end
  end

  // the engine's port contract: req and addr held until ack
  reg        ae_wait = 0;
  reg [18:0] ae_held;
  always @(posedge clk) begin
    if (ae_wait && (!ae_req || ae_addr != ae_held)) begin
      if (fails < 20) $display("FAIL engine dropped or moved its request before the ack");
      fails = fails + 1;
    end
    if (ae_ack) ae_wait <= 1'b0;
    else if (ae_req) begin ae_wait <= 1'b1; ae_held <= ae_addr; end
  end


  // the arbiter's side: an access, once started, runs to its last clock (a
  // grant over an access in flight restarts the count)
  reg       bx_busy = 0, bx_last = 0;
  reg [3:0] bx_c = 4'd0;
  always @(posedge clk) begin
    if (bx_busy && !bx_last && bus.c != bx_c + 4'd1) begin
      if (fails < 20) $display("FAIL arbiter cut an access short at clock %0d", bx_c);
      fails = fails + 1;
    end
    bx_busy <= bus.x_busy; bx_last <= bus.last; bx_c <= bus.c;
  end

  // ---- the SNES side ----
  task wr(input [23:0] a, input [7:0] d);
    begin
      @(negedge clk); addr = a; din = d;
      @(negedge clk); wr_end = 1;
      @(negedge clk); wr_end = 0;
      @(negedge clk);
    end
  endtask

  task rd(input [23:0] a, output [7:0] d);
    begin
      @(negedge clk); addr = a;
      @(negedge clk); @(negedge clk);
      d = dout;
    end
  endtask

  function [23:0] tbl(input integer o);    // table byte o, as the SNES addresses it
    tbl = (o < 1024) ? (24'h003400 + o) : (24'h003800 + (o - 1024));
  endfunction

  task check(input [255:0] what, input [31:0] got, input [31:0] want);
    if (got !== want) begin
      if (fails < 20) $display("FAIL %0s: got %h want %h", what, got, want);
      fails = fails + 1;
    end
  endtask

  task check_hit(input [23:0] a, input want);
    begin
      @(negedge clk); addr = a; #1;
      if (hit !== want) begin
        $display("FAIL decode: $%06h hit=%0d want %0d", a, hit, want); fails = fails + 1;
      end
    end
  endtask

  // ---- the run ----
  reg  [7:0]  fb [0:4271];                // regs 8, table 2048, OAM 544, results 1672
  reg [15:0]  info [0:1];
  localparam T0 = 8, O0 = 8 + 2048, R0 = 8 + 2048 + 544;
  integer cs, nf, f, k, bad, ncon, nres, guard, took, scribbles, maxpoll = 0;
  reg [7:0] b, st;
  string dir, fn;

  initial begin
    if (!$value$plusargs("case=%d", cs)) cs = 0;
`ifdef LEAN
    if (!$value$plusargs("dir=%s", dir)) dir = "../../cores/actor/tb/vlean";
`else
    if (!$value$plusargs("dir=%s", dir)) dir = "../../cores/actor/tb/vec";
`endif
    for (k = 0; k < 524288; k = k + 1) mem.mem[k] = $urandom;
    fn = $sformatf("%0s/case%02d_mem.hex", dir, cs);
    $readmemh(fn, mem.mem);
    fn = $sformatf("%0s/case%02d_info.hex", dir, cs);
    $readmemh(fn, info);
    nf = info[0];
    repeat (20) @(negedge clk);           // the engine's power-on reset

    // decode edges
    check_hit(24'h003400, 1); check_hit(24'h003BFF, 1); check_hit(24'h0033FF, 0);
    check_hit(24'h003C00, 0); check_hit(24'h003C1F, 0); check_hit(24'h003C20, 1);
    check_hit(24'h003C2F, 1); check_hit(24'h003C30, 0); check_hit(24'h803400, 1);
    check_hit(24'h403400, 0); check_hit(24'h326000, 1); check_hit(24'h326FFF, 1);
    check_hit(24'h325FFF, 0); check_hit(24'h327000, 0); check_hit(24'h336000, 0);
    check_hit(24'h306000, 0); check_hit(24'hB26800, 1); check_hit(24'h726000, 0);

    rd(24'h003C20, st);
    check("status after reset", st, 8'h02 | FEAT);   // idle, TAKEN
    wr(24'h003C28, info[1][7:0]); wr(24'h003C29, info[1][15:8]);
    wr(24'h003C20, 8'h02);                    // CLEAR
    guard = 0;
    do begin rd(24'h003C20, st); guard = guard + 1; end while (st[0] && guard < 1000);

    scribbles = 0;
    for (f = 0; f < nf; f = f + 1) begin
      fn = $sformatf("%0s/case%02d_f%03d.hex", dir, cs, f);
      $readmemh(fn, fb);
      for (k = 0; k < 2048; k = k + 1) wr(tbl(k), fb[T0 + k]);
      if (f == 0) begin                       // the table reads back
        bad = 0;
        for (k = 0; k < 2048; k = k + 1) begin
          rd(tbl(k), b);
          if (b !== fb[T0 + k]) begin
            if (bad == 0) $display("FAIL table byte %0d reads back %h want %h", k, b, fb[T0 + k]);
            bad = bad + 1;
          end
        end
        if (bad) fails = fails + 1;
      end
      wr(24'h003C24, fb[0]); wr(24'h003C25, fb[1]);
      wr(24'h003C26, fb[2]); wr(24'h003C27, fb[3]);
      wr(24'h003C22, fb[4]); wr(24'h003C21, fb[5]);
      if (f == 0) begin                       // the registers read back
        rd(24'h003C24, b); check("cam x low", b, fb[0]);
        rd(24'h003C27, b); check("cam y high", b, fb[3]);
        rd(24'h003C22, b); check("OBSEL", b, fb[4]);
        rd(24'h003C21, b); check("options", b, fb[5]);
        rd(24'h003C29, b); check("leave-out counter high", b, info[1][15:8]);
      end
      wr(24'h003C20, 8'h01);                  // GO
      rd(24'h003C20, st);
      check("status just after GO: busy, not taken, not ready", st, 8'h01 | FEAT);
      // poll; once TAKEN shows, write junk into the table like a 65816 already
      // building the next frame (the copy must have it all by then)
      took = 0; guard = 0;
      do begin
        rd(24'h003C20, st);
        if (st[1] && st[0] && !took) took = 1;   // TAKEN while still busy
        if (took && scribbles < 64 * (f + 1)) begin
          wr(tbl($urandom % 2048), $urandom);
          scribbles = scribbles + 1;
        end
        guard = guard + 1;
      end while (!st[3] && guard < 2000000);
      if (guard > maxpoll) maxpoll = guard;
      if (!st[3]) begin $display("FAIL case %0d frame %0d: RESULTS READY never came", cs, f); fails = fails + 1; f = nf; end
      if (st[0] || !st[1] || !st[2]) begin
        $display("FAIL case %0d frame %0d: status %02h at RESULTS READY", cs, f, st); fails = fails + 1;
      end
      if (!took) begin $display("FAIL case %0d frame %0d: TAKEN never seen while busy", cs, f); fails = fails + 1; end

      wr(24'h003C20, 8'h0C);                  // latch both
      bad = 0;
      for (k = 0; k < 544; k = k + 1) begin
        rd(24'h326000 + k, b);
        if (b !== fb[O0 + k]) begin
          if (bad < 4) $display("FAIL case %0d frame %0d: OAM byte %0d got %h want %h", cs, f, k, b, fb[O0 + k]);
          bad = bad + 1;
        end
      end
      ncon = fb[R0 + 2] + 256 * fb[R0 + 3];
      nres = 136 + 6 * ncon;
      for (k = 0; k < nres; k = k + 1) begin
        rd((k[0] ? 24'hB26800 : 24'h326800) + k, b);   // and the $B2 mirror
        if (b !== fb[R0 + k]) begin
          if (bad < 4) $display("FAIL case %0d frame %0d: results byte %0d got %h want %h", cs, f, k, b, fb[R0 + k]);
          bad = bad + 1;
        end
      end
      rd(24'h003C2A, b); check("frame low", b, fb[R0]);
      rd(24'h003C2B, b); check("frame high", b, fb[R0 + 1]);
      if (bad) begin fails = fails + 1; f = nf; end
    end

    $display("case %0d: longest run %0d status polls (~%0d clocks)", cs, maxpoll, 3 * maxpoll);
    if (fails == 0) $display("PASS hx_ae_if case %0d: %0d frames through the SNES windows, decode, status, readback", cs, nf);
    else            $display("FAIL hx_ae_if case %0d: %0d checks", cs, fails);
    $finish;
  end
endmodule
