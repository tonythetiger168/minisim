module m(input logic clk, input logic [7:0] a, output logic [7:0] y);
  logic [7:0] spare;
  logic [7:0] r;
  always_ff @(posedge clk) r <= a;
  assign y = r;
endmodule
