module tb_count;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 0, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0;
    #30 if (q !== 4'd3) $fatal(1, "count failed: q=%0d", q);
    $display("TEST PASSED");
    $finish;
  end
endmodule
