// Per-instance monitors that wait: -compile shares one coroutine between the
// instances (codegen.hpp evCoOk / shareEv), with the strings, constants,
// wide constants and system task arguments that differ as instance slots.
module mon #(parameter [47:0] NAME = "TILE00", parameter [63:0] BASE = 64'h1000, parameter integer ID = 0) (input clk, input [7:0] d);
  integer cnt = 0;
  reg [7:0] last = 0;
  reg [1023:0] msg;
  reg [63:0] addr;
  always begin
    @(posedge clk);
    if (d != last) begin cnt = cnt + 1; last = d; end
    addr = BASE + 64'h0000_00F0_0000_0000 + d;
    repeat (2) @(posedge clk);
    if (cnt == 5) begin
      msg = {NAME, " saw five changes"};
      $display("%m %s mon %0d: five changes at %0t last=%0d addr=%h", NAME, ID, $time, last, addr);
      $display("%0s", msg);
    end
    if (addr == BASE + 64'hF0_0000_0000 + 8'd42) $display("TILE%0d hit 42", ID);
  end
endmodule
module coshare;
  reg clk = 0; always #5 clk = ~clk;
  reg [7:0] a = 0, b = 100, c = 7;
  always @(negedge clk) begin a <= a + 1; b <= b + 3; if (a[1]) c <= c ^ a; end
  mon #("TILE00", 64'h8000_0000_1000, 0) m0(clk, a);
  mon #("TILE01", 64'h8000_0000_2000, 1) m1(clk, b);
  mon #("TILE10", 64'h8000_0000_3000, 2) m2(clk, c);
  mon #("TILE11", 64'h9000_0000_4000, 3) m3(clk, a ^ b);
  initial begin #600; $display("cnt %0d %0d %0d %0d", m0.cnt, m1.cnt, m2.cnt, m3.cnt); $finish; end
endmodule
