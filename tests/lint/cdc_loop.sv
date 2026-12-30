// A loop through two whole words (x feeds y, y feeds x). The flops behind
// it trace into the loop from different ends: the first half from x, the
// second from y, on different threads with -threads. Every signal of the
// loop has the same sources, so each flop crosses from both domains and the
// findings do not depend on -threads.
module cdc_loop (input logic aclk, bclk, cclk, input logic da, db);
  logic qa, qb;
  always_ff @(posedge aclk) qa <= da;
  always_ff @(posedge bclk) qb <= db;
  logic [7:0] x, y;
  assign x = (y << 1) | 8'(qa);
  assign y = (x << 1) | 8'(qb);
  logic [399:0] rx, ry;
  for (genvar i = 0; i < 400; i++) begin : gx
    always_ff @(posedge cclk) rx[i] <= x[i % 8];
  end
  for (genvar i = 0; i < 400; i++) begin : gy
    always_ff @(posedge cclk) ry[i] <= y[i % 8];
  end
endmodule
