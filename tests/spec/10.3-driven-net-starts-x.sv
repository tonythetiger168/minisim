// IEEE 1800-2023 10.3, 4.8: a net that a continuous assignment, a port or
// a gate drives takes its driver's x at time 0 with no event, so a process
// waiting on it does not run while every input is still x (as Icarus and
// the commercial simulators have it).
module sub(input i, output o);
  assign o = ~i;
endmodule
module top;
  reg r;
  wire w;
  assign w = r;
  wire w2 = r & 1'b1;
  wire o;
  sub u(.i(r), .o(o));
  wire q;
  bufif1 g(q, r, 1'b1);
  integer n = 0;
  always @(w or w2 or o or q) n = n + 1;
  initial begin
    #1 $display("events at 0: %0d", n);
    r = 1;
    #1 $display("at 1: w=%b w2=%b o=%b q=%b, woke %0s", w, w2, o, q, n > 0 ? "yes" : "no");
  end
endmodule
//> events at 0: 0
//> at 1: w=1 w2=1 o=0 q=1, woke yes
