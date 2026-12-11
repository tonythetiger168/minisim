// -2state-only: the compiled domain reads an unknown input from the
// testbench as its value bits (X as 0), like a 2-state simulator, instead
// of falling back to the 4-state pass. The 4-state build keeps acc at X.
module twox;
  logic clk = 0;
  logic [7:0] in = 'x;
  logic [15:0] acc = 0;
  always_ff @(posedge clk) acc <= acc + {8'd0, in};
  always #5 clk = ~clk;
  initial begin
    repeat (4) @(posedge clk);
    #1 in = 8'd5;
    repeat (10) @(posedge clk);
    #1 $display("acc=%0d", acc);
    $finish;
  end
endmodule
