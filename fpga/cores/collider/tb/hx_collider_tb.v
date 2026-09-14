`timescale 1ns / 1ps
// ============================================================
//  hx_collider_tb.v -- co-sim of hx_collider against collide_ref.c
//
//  Loads vec/caseNN_* (pick with +case=N), runs the engine against a PSRAM
//  model with random 1-12 cycle latency, and compares the result bytes with
//  the golden. The model also checks the port contract: rd_req and rd_addr
//  must stay put until rd_ack, and every read must be even and in range.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_collider_tb;

reg clk = 1'b0;
always #5 clk = ~clk;

reg         rst = 1'b1;
reg         start = 1'b0;
reg  [23:0] table_base = 24'd0;
reg  [6:0]  n_actors = 7'd0;
wire        busy, done;
wire        rd_req;
wire [23:0] rd_addr;
reg         rd_ack = 1'b0;
reg  [15:0] rd_data = 16'd0;
wire        res_we;
wire [8:0]  res_addr;
wire [7:0]  res_data;

hx_collider dut (
  .clk(clk), .rst(rst),
  .start(start), .table_base(table_base), .n_actors(n_actors),
  .busy(busy), .done(done),
  .rd_req(rd_req), .rd_addr(rd_addr), .rd_ack(rd_ack), .rd_data(rd_data),
  .res_we(res_we), .res_addr(res_addr), .res_data(res_data)
);

reg  [7:0]  mem    [0:65535];
reg  [7:0]  gold   [0:385];
reg  [7:0]  res    [0:385];
reg  [23:0] params [0:1];

integer errors = 0;
integer reads  = 0;

// ---- PSRAM model -------------------------------------------------------------
reg         waiting = 1'b0;
reg  [23:0] req_addr;
integer     lat;

always @(posedge clk) begin
  rd_ack <= 1'b0;
  if (!waiting) begin
    if (rd_req && !rd_ack) begin
      if (rd_addr[0] || rd_addr[23:16] != 8'd0) begin
        $display("FAIL: bad read address %06x", rd_addr);
        errors = errors + 1;
      end
      waiting  <= 1'b1;
      req_addr <= rd_addr;
      lat      <= 1 + ($urandom % 12);
    end
  end else begin
    if (!rd_req || rd_addr != req_addr) begin
      $display("FAIL: rd_req/rd_addr not held until rd_ack (%06x -> %06x, req=%0d)",
               req_addr, rd_addr, rd_req);
      errors = errors + 1;
    end
    if (lat <= 1) begin
      rd_ack  <= 1'b1;
      rd_data <= {mem[{req_addr[15:1], 1'b0}], mem[{req_addr[15:1], 1'b1}]};
      waiting <= 1'b0;
      reads    = reads + 1;
    end else
      lat <= lat - 1;
  end
end

always @(posedge clk) if (res_we) res[res_addr] <= res_data;

// ---- run one case ------------------------------------------------------------
integer cs, k, cycles, ngold, bad;
string  fp, fg, fq;

initial begin
  if (!$value$plusargs("case=%d", cs)) cs = 0;
  fp = $sformatf("vec/case%02d_psram.hex", cs);
  fg = $sformatf("vec/case%02d_gold.hex", cs);
  fq = $sformatf("vec/case%02d_params.hex", cs);
  $readmemh(fp, mem);
  $readmemh(fg, gold);
  $readmemh(fq, params);
  for (k = 0; k < 386; k = k + 1) res[k] = 8'hEE;

  table_base = params[0];
  n_actors   = params[1][6:0];

  repeat (4) @(posedge clk);
  rst <= 1'b0;
  @(posedge clk);
  start <= 1'b1;
  @(posedge clk);
  start <= 1'b0;

  cycles = 0;
  while (!done && cycles < 5000000) begin
    @(posedge clk);
    cycles = cycles + 1;
  end
  @(posedge clk);                         // let the last result byte land

  if (!done && cycles >= 5000000) begin
    $display("FAIL case %0d: timeout (engine never finished)", cs);
    $finish;
  end

  ngold = 2 + 6 * gold[0];
  bad = 0;
  for (k = 0; k < ngold; k = k + 1)
    if (res[k] !== gold[k]) begin
      if (bad < 8)
        $display("FAIL case %0d: byte %0d got %02x want %02x", cs, k, res[k], gold[k]);
      bad = bad + 1;
    end
  errors = errors + bad;

  $display("case %0d: n=%0d contacts=%0d overflow=%0d cycles=%0d reads=%0d %s",
           cs, n_actors, res[0], res[1], cycles, reads, (errors == 0) ? "OK" : "FAIL");
  $finish;
end

endmodule
