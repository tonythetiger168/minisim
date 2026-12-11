// IEEE 1800-2023 6.6.5, 23.3.3.7: a tri0 net connected to a one-bit input
// port. The port's net inside the child sees the tri0's value: 0 from its
// pull when no strong driver is on, and the driven value otherwise.
module rx(input logic d_i);
endmodule
module top;
  tri0 s;
  logic oe = 0, o = 0;
  assign s = oe ? o : 1'bz;
  rx r (.d_i(s));
  initial begin
    #1 $display("A s=%b d_i=%b", s, r.d_i);
    oe = 1; o = 1; #1 $display("B s=%b d_i=%b", s, r.d_i);
    o = 0; #1 $display("C s=%b d_i=%b", s, r.d_i);
    oe = 0; #1 $display("D s=%b d_i=%b", s, r.d_i);
    o = 1; #1 $display("E s=%b d_i=%b", s, r.d_i);
    oe = 1; #1 $display("F s=%b d_i=%b", s, r.d_i);
  end
endmodule
//> A s=0 d_i=0
//> B s=1 d_i=1
//> C s=0 d_i=0
//> D s=0 d_i=0
//> E s=0 d_i=0
//> F s=1 d_i=1
