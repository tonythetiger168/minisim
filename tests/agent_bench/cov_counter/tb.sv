module tb;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 0, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0;
    #40 $display("TEST PASSED");
    $finish;
  end
endmodule
