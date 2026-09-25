`timescale 1 ns / 1 ns
// ============================================================
//  hx_psram_arb.v — two engines, one PSRAM port (T8).
//
//  Until T8 the copy engine was the only thing behind hx_eng_psram. The
//  queue filler is the second, so something has to decide which of them
//  owns the port. The rule is round-robin at the granularity of one
//  access: a grant is taken only when the port is free, and it is held
//  until the access acknowledges. Holding it is what keeps the
//  abort-and-retry hx_eng_psram already does: an access the SD DMA cuts
//  into is retried under the same grant instead of losing the bus to the
//  other client half way through.
//
//  Neither client is starved: after an access the other one is preferred.
//  The filler asks for one word per sample it needs, about 6% of the bus
//  at sixteen channels, so the copy engine barely feels it.
//
//  The one-cycle gap after an acknowledgement is deliberate. hx_eng_psram
//  leaves its E_ACK state only when the request drops, so granting again
//  on the very next cycle would hold it there for ever.
//
//  A grant is also dropped when the client that holds it withdraws before
//  its access has started. Without that the port deadlocks: the grant waits
//  for an acknowledgement that will never come because nothing was ever
//  started, and every later request from either client waits behind it for
//  ever. Only while no access is in flight -- changing the address under a
//  running access would hand the data to the wrong client.
//
//  Public domain (CC0). No warranty.
// ============================================================
module hx_psram_arb (
  input             clk,

  // ---- client 0: the copy engine ----
  input             r0_req,
  input             r0_we,
  input      [23:0] r0_addr,
  input      [15:0] r0_wdata,
  output reg        r0_ack,
  output     [15:0] r0_rdata,

  // ---- client 1: the queue filler ----
  input             r1_req,
  input             r1_we,
  input      [23:0] r1_addr,
  input      [15:0] r1_wdata,
  output reg        r1_ack,
  output     [15:0] r1_rdata,

  // ---- the shared port ----
  output            p_req,
  output            p_we,
  output     [23:0] p_addr,
  output     [15:0] p_wdata,
  input             p_ack,
  input      [15:0] p_rdata,
  input             p_active        // the port has an access in flight
);

  reg held   = 1'b0;                // a grant is in force
  reg owner  = 1'b0;                // who holds it (0 = copy engine)
  reg prefer = 1'b0;                // who gets the next free grant

  always @(posedge clk) begin
    r0_ack <= 1'b0;
    r1_ack <= 1'b0;
    if (held & ~p_ack & ~p_active & ~(owner ? r1_req : r0_req)) begin
      held   <= 1'b0;                  // withdrawn before it started
      prefer <= ~owner;
    end else if (held) begin
      if (p_ack) begin
        // hand the result to whoever asked, then step the preference so
        // the other client goes first next time
        if (owner) r1_ack <= 1'b1;
        else       r0_ack <= 1'b1;
        held   <= 1'b0;
        prefer <= ~owner;
      end
    end else if (r0_req | r1_req) begin
      // both asking: the preferred one wins. One asking: it wins.
      owner <= (r0_req & r1_req) ? prefer : r1_req;
      held  <= 1'b1;
    end
  end

  assign p_req   = held & (owner ? r1_req   : r0_req);
  assign p_we    = held & (owner ? r1_we    : r0_we);
  assign p_addr  =         owner ? r1_addr  : r0_addr;
  assign p_wdata =         owner ? r1_wdata : r0_wdata;

  assign r0_rdata = p_rdata;
  assign r1_rdata = p_rdata;

endmodule
