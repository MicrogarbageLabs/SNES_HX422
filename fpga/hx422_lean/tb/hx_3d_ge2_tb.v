`timescale 1 ns / 1 ns
// ============================================================
//  hx_3d_ge2_tb.v -- the second geometry engine against its simulator
//  (emu/r3d_ge2.h), call by call and clock by clock: a frame's calls as
//  the reader writes them into the RF, each run; at every RAST the raster's
//  fields must be the simulator's, at every DONE busy's clocks must be its
//  count, and at the end the register file must be its register file.
//
//    r3d_ge2cost -hex                    hx_3d_ge2_uc.hex, hx_3d_ge2_rf.hex
//    r3d_ge2cost <dir> 1 -vec ge2.vec    the vectors (a flight's first frame)
//    r3d_ge2cost -rand K SEED -vec FILE  or K random calls (corners about the near plane, stamps)
//    (hx_3d_geo_rt.hex beside them: the reciprocal's table)
//    iverilog -g2012 -o ge2_sim tb/hx_3d_ge2_tb.v hx_3d_ge2.v
//    vvp -n ge2_sim [+vec=FILE]          (in the folder with the files; ge2.vec)
//
//  The vectors: 0 a w, an RF write; 1 e, run from e; 2 f0.., a RAST's
//  fields; 3 c, done and busy's clocks; 5 f d, a field set (a call the first
//  engine's program ran: a corner behind the near plane); 4, the end, then
//  the RF's 512 words. The raster's answer here: rast_done the clock after
//  rast_go, as the simulator counts it.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_3d_ge2_tb;
  reg         clk = 1'b0;
  always #5 clk = ~clk;
  reg         start = 1'b0;
  reg   [8:0] entry = 9'd0;
  wire        busy;
  reg         ext_we = 1'b0;
  reg   [8:0] ext_wa = 9'd0;
  reg  [47:0] ext_wd = 48'd0;
  wire        out_we, rast_go;
  wire  [4:0] out_f;
  wire [47:0] out_d;
  reg         rast_done = 1'b0;
  hx_3d_ge2 u (.clk(clk), .start(start), .entry(entry), .busy(busy), .ext_we(ext_we), .ext_wa(ext_wa), .ext_wd(ext_wd),
               .out_we(out_we), .out_f(out_f), .out_d(out_d), .rast_go(rast_go), .rast_done(rast_done));

  reg  [47:0] outs [0:31];
  integer     k;
  initial for (k = 0; k < 32; k = k + 1) outs[k] = 48'd0;
  always @(posedge clk) begin
    if (out_we) outs[out_f] <= out_d;
    rast_done <= rast_go & ~rast_done;
  end

  integer     fd, r, typ, a, f, calls, rasts, bad_f, bad_c, bad_r, shown, cyc, want, i, total;
  reg  [47:0] d;
  reg         prev_go;
  reg [8*200-1:0] vname;
  initial begin
    if (!$value$plusargs("vec=%s", vname)) vname = "ge2.vec";
    fd = $fopen(vname, "r");
    if (fd == 0) begin $display("%0s: not there", vname); $finish; end
    calls = 0; rasts = 0; bad_f = 0; bad_c = 0; bad_r = 0; shown = 0; total = 0;
    repeat (4) @(negedge clk);
    typ = 0;
    while (typ != 4) begin
      r = $fscanf(fd, "%d", typ);
      if (r != 1) begin $display("ge2.vec: ended early"); $finish; end
      if (typ == 0) begin
        r = $fscanf(fd, "%h %h", a, d);
        ext_we = 1'b1; ext_wa = a[8:0]; ext_wd = d;
        @(negedge clk);
        ext_we = 1'b0;
      end else if (typ == 5) begin
        r = $fscanf(fd, "%h %h", a, d);
        outs[a[4:0]] = d;
      end else if (typ == 1) begin
        r = $fscanf(fd, "%h", a);
        entry = a[8:0];
        @(negedge clk);
        start = 1'b1;
        @(negedge clk);
        start = 1'b0;
        cyc = 0; prev_go = 1'b0;
        while (busy) begin
          cyc = cyc + 1;
          if (rast_go && !prev_go) begin          // a RAST: its fields against the next line's
            r = $fscanf(fd, "%d", typ);
            if (typ != 2) begin $display("call %0d: a RAST the simulator doesn't have", calls); $finish; end
            rasts = rasts + 1;
            for (f = 0; f < 24; f = f + 1) begin         // (r3d_geo.h's O_NF fields)
              r = $fscanf(fd, "%h", d);
              if (outs[f] !== d) begin
                bad_f = bad_f + 1;
                if (shown < 12) begin shown = shown + 1; $display("call %0d: field %0d is %h, the simulator's %h", calls, f, outs[f], d); end
              end
            end
          end
          prev_go = rast_go;
          @(negedge clk);
        end
        r = $fscanf(fd, "%d", typ);
        if (typ != 3) begin $display("call %0d: done with a RAST of the simulator's not made", calls); $finish; end
        r = $fscanf(fd, "%h", want);
        total = total + cyc;
        if (cyc != want) begin
          bad_c = bad_c + 1;
          if (shown < 12) begin shown = shown + 1; $display("call %0d: %0d clocks, the simulator's %0d", calls, cyc, want); end
        end
        calls = calls + 1;
      end
    end
    for (i = 0; i < 512; i = i + 1) begin
      r = $fscanf(fd, "%h", d);
      if (u.rfa[i] !== d || u.rfb[i] !== d) begin
        bad_r = bad_r + 1;
        if (shown < 12) begin shown = shown + 1; $display("RF %0d is %h (B's %h), the simulator's %h", i, u.rfa[i], u.rfb[i], d); end
      end
    end
    $display("hx_3d_ge2: %0d calls, %0d RASTs, %0d clocks: %0d fields differ, %0d calls' clocks, %0d RF words: %s",
             calls, rasts, total, bad_f, bad_c, bad_r, (bad_f == 0 && bad_c == 0 && bad_r == 0) ? "PASS" : "FAIL");
    $finish;
  end
endmodule
