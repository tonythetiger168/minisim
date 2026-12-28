// IEEE 1800-2023 9.4.2: an event expression may be a real, here a member
// of a net of a user-defined struct nettype (6.6.7): any change of its
// value is an event.
//! icarus-skip: Icarus 13 does not support nettype
typedef struct { real v; real g; } node_t;
function automatic node_t sum(input node_t d[]);
  sum = '{0.0, 0.0};
  foreach (d[i]) begin sum.v += d[i].v; sum.g += d[i].g; end
endfunction
nettype node_t node_net with sum;
module top;
  timeunit 1ns; timeprecision 1ns;
  node_t a = '{1.0, 0.5}, b = '{0.25, 0.5};
  node_net n;
  assign n = a;
  assign n = b;
  always @(n.v) $display("%0t v=%0.2f", $time, n.v);
  always @(n.g) $display("%0t g=%0.2f", $time, n.g);
  initial begin
    #1 a.v = 2.0;
    #1 b.g = 1.0;
    #1 a.v = 2.0;   // no change: no event
  end
endmodule
//> 0 v=1.25
//> 0 g=1.00
//> 1 v=2.25
//> 2 g=1.50
