module tb_load;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 4'd7, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0; load = 1;
    #10 load = 0;
    if (q !== 4'd7) $fatal(1, "load failed: q=%0d", q);
    $display("TEST PASSED");
    $finish;
  end
endmodule
