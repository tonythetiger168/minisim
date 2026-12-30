module m(input logic en, input logic [3:0] a, output logic [3:0] y);
  always_comb begin
    if (en) y = a;
  end
endmodule
