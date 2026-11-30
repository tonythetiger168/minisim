// IEEE 1800-2023 10.3.2: a continuous assignment whose right side reads
// bits of its own target (a Gray-to-binary decoder, b[k] = b[k+1] ^ g[k])
// settles bit by bit to the value every other simulator gives.
module top;
  reg [4:0] g;
  wire [4:0] b;
  assign b[4:0] = {1'b0, b[4:1]} ^ g[4:0];
  initial begin
    g = 0;
    #1 $display("b=%b", b);
    g = 5'b10110;
    #1 $display("b=%b", b);
  end
endmodule
//> b=00000
//> b=11011
