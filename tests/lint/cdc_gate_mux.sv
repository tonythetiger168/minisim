// A clock gate behind a clock mux: the gated clock is still the mux's clock,
// so flops on the two are one domain (no crossing). The two clocks of the
// mux are not the mux's clock: a flop on one of them, read on the mux's
// clock, is a crossing.
module cdc_gate_mux (input logic clk_a, clk_b, sel, en_i, d);
  logic sel_q;
  always_ff @(posedge clk_a) sel_q <= sel;
  logic clk_m;
  assign clk_m = (sel_q & clk_b) | (~sel_q & clk_a);
  logic en_latch, clk_g;
  always_latch if (!clk_m) en_latch = en_i;
  assign clk_g = en_latch & clk_m;
  logic q_m, q_g, q_a;
  always_ff @(posedge clk_m) q_m <= d;
  always_ff @(posedge clk_g) q_g <= q_m;   // same domain: no finding
  always_ff @(posedge clk_a) q_a <= d;
  logic q_x;
  always_ff @(posedge clk_g) q_x <= q_a;   // clk_a -> the mux's clock
endmodule
