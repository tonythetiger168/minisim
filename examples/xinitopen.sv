// -x-initial 0: a net that nothing drives (an input port left open, as
// OpenPiton's system leaves chip.oram_on), or a bit no driver reaches, reads 0, as in Verilator, so the
// design can run 2-state. Without the option it is z (23.3.2).
// tests/msim_compile.cmake checks the printed values.
module xo_sub(input a, input [3:0] b, input clk, output reg [7:0] n);
  always @(posedge clk) n <= n + (a ? 8'd5 : 8'd1) + {4'd0, b};
  initial n = 0;
endmodule
module xinitopen;
  reg clk = 0;
  wire [7:0] n;
  wire [3:0] part;                 // bits [3:2] have no driver
  assign part[1:0] = 2'b11;
  wire [99:0] wide;                // bits [99:70] have no driver
  assign wide[69:0] = {70{1'b1}};
  xo_sub u(.clk(clk), .n(n));
  always #5 clk = ~clk;
  initial begin
    #52 $display("a=%b b=%b n=%0d part=%b wide=%h", u.a, u.b, n, part, wide);
    $finish;
  end
endmodule
