`timescale 1ns / 1ps
// ============================================================
//  hx_m7_tb.v -- co-simulation of hx_m7.v against the golden model.
//
//  Replays vec/cases.hex (gen_vectors.c): for each case it writes the
//  registers and the points while idle, writes the command, waits for
//  idle, and compares the registers, the table image (after a LATCH) and
//  the point results with the model's, byte for byte.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_m7_tb;

localparam CASE_BYTES = 3904;
parameter UC = "../m7_ucode.hex";
parameter RF = "../m7_rf.hex";
localparam MAXC = 900;

reg clk = 1'b0;
always #5 clk = ~clk;

reg         rst = 1'b1;
reg         reg_we = 1'b0;
reg  [4:0]  reg_wa = 5'd0, reg_ra = 5'd0;
reg  [7:0]  reg_wd = 8'd0;
wire [7:0]  reg_rd;
reg         tbl_latch = 1'b0;
reg  [10:0] tbl_ra = 11'd0;
wire [7:0]  tbl_rd;
reg         pt_we = 1'b0;
reg  [10:0] pt_wa = 11'd0, pt_ra = 11'd0;
reg  [7:0]  pt_wd = 8'd0;
wire [7:0]  pt_rd;
wire        busy;

hx_m7 #(.UCODE(UC), .RFINIT(RF)) dut (
  .clk(clk), .rst(rst),
  .reg_we(reg_we), .reg_wa(reg_wa), .reg_wd(reg_wd), .reg_ra(reg_ra), .reg_rd(reg_rd),
  .tbl_latch(tbl_latch), .tbl_ra(tbl_ra), .tbl_rd(tbl_rd),
  .pt_we(pt_we), .pt_wa(pt_wa), .pt_wd(pt_wd), .pt_ra(pt_ra), .pt_rd(pt_rd),
  .busy(busy)
);

reg [7:0] v [0:MAXC * CASE_BYTES - 1];
integer ncase, c, k, b, errs, cyc, maxcyc, base, fd, r;
reg [7:0] cmd;

task wr(input [4:0] a, input [7:0] d);
  begin
    @(negedge clk); reg_we = 1'b1; reg_wa = a; reg_wd = d;
    @(negedge clk); reg_we = 1'b0;
  end
endtask

initial begin
  fd = $fopen("vec/ncases.txt", "r");
  r = $fscanf(fd, "%d", ncase);
  $fclose(fd);
  $readmemh("vec/cases.hex", v);
  errs = 0;
  maxcyc = 0;
  repeat (4) @(negedge clk);
  rst = 1'b0;

  for (c = 0; c < ncase; c = c + 1) begin
    base = c * CASE_BYTES;
    cmd  = v[base];
    for (k = 1; k < 24; k = k + 1) wr(k[4:0], v[base + k]);
    for (k = 0; k < 128; k = k + 1)
      for (b = 0; b < 6; b = b + 1) begin
        @(negedge clk); pt_we = 1'b1; pt_wa = k * 16 + b; pt_wd = v[base + 32 + k * 6 + b];
        @(negedge clk); pt_we = 1'b0;
      end
    wr(5'd0, cmd);
    cyc = 0;
    @(negedge clk);
    while (busy) begin
      @(negedge clk); cyc = cyc + 1;
      if (cyc > 2000000) begin $display("FAIL case %0d (cmd %02h): still busy after %0d clocks", c, cmd, cyc); $finish; end
    end
    if (cyc > maxcyc) maxcyc = cyc;
    if ($test$plusargs("cycles")) $display("case %0d cmd %02h: %0d clocks", c, cmd, cyc);

    // the registers (all but the status)
    for (k = 1; k < 32; k = k + 1) begin
      reg_ra = k; @(negedge clk); @(negedge clk);   // a register read takes a clock
      if (reg_rd !== v[base + 800 + k]) begin
        if (errs < 20) $display("FAIL case %0d (cmd %02h): reg %0d = %02h, want %02h", c, cmd, k, reg_rd, v[base + 800 + k]);
        errs = errs + 1;
      end
    end
    // the table image
    if (cmd[1]) begin
      @(negedge clk); tbl_latch = 1'b1; @(negedge clk); tbl_latch = 1'b0;
      for (k = 0; k < 2048; k = k + 1) begin
        tbl_ra = k; @(negedge clk); @(negedge clk);
        if (tbl_rd !== v[base + 832 + k]) begin
          if (errs < 20) $display("FAIL case %0d (cmd %02h): table byte %0d = %02h, want %02h", c, cmd, k, tbl_rd, v[base + 832 + k]);
          errs = errs + 1;
        end
      end
    end
    // the point results
    if (cmd[2]) begin
      for (k = 0; k < 128; k = k + 1)
        for (b = 0; b < 8; b = b + 1) begin
          pt_ra = k * 16 + 8 + b; @(negedge clk); @(negedge clk);
          if (pt_rd !== v[base + 2880 + k * 8 + b]) begin
            if (errs < 20) $display("FAIL case %0d (cmd %02h): point %0d byte %0d = %02h, want %02h", c, cmd, k, b, pt_rd,
                                    v[base + 2880 + k * 8 + b]);
            errs = errs + 1;
          end
        end
    end
    if (errs != 0 && $test$plusargs("stop")) c = ncase;   // a negative control: the first is enough
  end
  if (errs == 0) $display("PASS: %0d cases bit-exact, longest command %0d clocks", ncase, maxcyc);
  else $display("FAIL: %0d mismatches over %0d cases", errs, ncase);
  $finish;
end

endmodule
