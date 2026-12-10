// Same-shaped monitors that differ only in a string-typed literal (firtool
// assertion blocks: filename = "Foo.scala"): -compile shares one coroutine
// with the literal as an instance slot (SLIT[n + D]), so the literal must
// not be a cached static constant.
module smonA (input clk, input [7:0] d);
  string filename;
  integer cnt = 0;
  always begin
    @(posedge clk);
    cnt = cnt + 1;
    filename = "DCacheWrapper.scala";
    repeat (2) @(posedge clk);
    if (cnt % 7 == 3) $display("smon: %s at %0t", filename, $time);
  end
endmodule
module smonB (input clk, input [7:0] d);
  string filename;
  integer cnt = 0;
  always begin
    @(posedge clk);
    cnt = cnt + 1;
    filename = "LoadQueue.scala";
    repeat (2) @(posedge clk);
    if (cnt % 7 == 3) $display("smon: %s at %0t", filename, $time);
  end
endmodule
module costrlit;
  reg clk = 0; always #5 clk = ~clk;
  reg [7:0] a = 0, b = 100;
  always @(negedge clk) begin a <= a + 1; b <= b + 3; end
  smonA m0(clk, a);
  smonB m1(clk, b);
  smonA m2(clk, a ^ b);
  smonB m3(clk, ~a);
  initial begin #600; $display("cnt %0d %0d %0d %0d %s %s", m0.cnt, m1.cnt, m2.cnt, m3.cnt, m0.filename, m3.filename); $finish; end
endmodule
