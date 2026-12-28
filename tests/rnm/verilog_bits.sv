// Plain Verilog-2001 real-number models: a real cannot be a port there, so
// it crosses ports as 64 bits ($realtobits / $bitstoreal, IEEE 1800-2023
// 20.5). A 4-bit DAC and ADC written that way.
//! args: -top tb
//> 0 0.0000 0
//> 5 0.3125 5
//> 15 0.9375 15
module vdac (input [3:0] code, output [63:0] vbits);
  real v;
  always @(code) v = code / 16.0;
  assign vbits = $realtobits(v);
endmodule
module vadc (input [63:0] vbits, input clk, output reg [3:0] code);
  real v;
  always @(posedge clk) begin
    v = $bitstoreal(vbits);
    code <= $rtoi(v * 16.0);
  end
endmodule
module tb;
  reg [3:0] c;
  wire [63:0] vb;
  wire [3:0] back;
  reg clk;
  vdac d (.code(c), .vbits(vb));
  vadc a (.vbits(vb), .clk(clk), .code(back));
  initial begin
    clk = 0;
    c = 0;  #1 clk = 1; #1 clk = 0; $display("%0d %0.4f %0d", c, $bitstoreal(vb), back);
    c = 5;  #1 clk = 1; #1 clk = 0; $display("%0d %0.4f %0d", c, $bitstoreal(vb), back);
    c = 15; #1 clk = 1; #1 clk = 0; $display("%0d %0.4f %0d", c, $bitstoreal(vb), back);
  end
endmodule
