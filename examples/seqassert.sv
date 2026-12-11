// Clocked blocks with simple immediate assertions (Chisel's
// `assert__x: assert(c)` inside `always @(posedge clock)`, beside the
// register writes): with -compile they run in the cycle domain, the
// condition computed there and the counts, $assertoff and the actions
// through the kernel. Against the interpreter.
module seqassert;
  logic clk = 0, rst = 1;
  logic [7:0] c, tab, q;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    if (rst) c <= 0; else c <= c + 8'd1;
    tab <= c;
    if (!rst & c[0]) assert__a: assert(c != 8'd41);
    if (!rst) assert__b: assert(tab[3:0] != 4'd9 || c[7]) else $error("tab hit %0d", c);
    if (!rst & c[1]) assert__c: assert(c[2]) $display("pass c=%0d", c);
  end
  always @(posedge clk) q <= c ^ 8'h5a;
  always @(posedge clk) assert__q: assert(q != 8'h5d) else $display("q fail c=%0d q=%h", c, q);
  initial begin
    repeat (3) @(posedge clk); rst <= 0;
    repeat (20) @(posedge clk); @(negedge clk); $assertoff;
    repeat (10) @(posedge clk); @(negedge clk); $asserton;
    repeat (30) @(posedge clk); @(negedge clk); $display("c=%0d", c); $finish;
  end
endmodule
