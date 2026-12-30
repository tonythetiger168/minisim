// magent improve benchmark task: a bug the regression shows.
module dut(input logic clk, rst, load, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) begin
    if (rst) q <= 0;
    else if (load) q <= d + 1;
    else q <= q + 1;
  end
endmodule
