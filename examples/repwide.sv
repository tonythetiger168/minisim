// Wide replications in -compile (REP): the AND-OR bus mux of OpenC910's
// PIU, ({535{sel[i]}} & bus_i) | ..., and wide operands replicated a few
// times. Each copy goes into place once; it used to be one concatenation
// per copy of an ever longer result. Select bits go X and Z too.
module repwide;
  reg [4:0] sel;
  reg [199:0] b0, b1, b2, b3, b4;
  reg [69:0] w;
  reg signed [39:0] sg;
  wire [199:0] bus = ({200{sel[0]}} & b0) | ({200{sel[1]}} & b1) | ({200{sel[2]}} & b2) |
                     ({200{sel[3]}} & b3) | ({200{sel[4]}} & b4);
  wire [209:0] w3 = {3{w}};
  wire [79:0] s2 = {2{sg}};
  wire [129:0] one = {1{w, 60'h0}};
  integer i;
  reg [63:0] r = 64'h9e3779b97f4a7c15;
  function [199:0] rnd200; input integer k; integer j; begin
    for (j = 0; j < 4; j = j + 1) begin r = r ^ (r << 13); r = r ^ (r >> 7); r = r ^ (r << 17); rnd200 = {rnd200[135:0], r}; end
  end endfunction
  initial begin
    for (i = 0; i < 12; i = i + 1) begin
      b0 = rnd200(0); b1 = rnd200(1); b2 = rnd200(2); b3 = rnd200(3); b4 = rnd200(4);
      sel = 5'b1 << (i % 5);
      if (i == 7) sel = 5'b0x010;
      if (i == 9) sel = 5'bz0000;
      w = rnd200(5) ^ i;
      if (i == 10) w[3] = 1'bx;
      sg = -i * 12345;
      #1 $display("%0d %h %h %h %h", i, bus, w3, s2, one);
    end
  end
endmodule
