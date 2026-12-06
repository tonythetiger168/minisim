// A process with waits inside its body: in -compile its runs between waits
// become plain functions (codegen.hpp splitCo), entered at any label jumped
// to from outside and returning where to go on.
module coseg;
  reg clk = 0; always #5 clk = ~clk;
  integer i, n = 0, m = 0;
  reg [7:0] r = 0;
  task bump; begin n = n + 1; if (n == 50) begin $display("fifty at %0t", $time); end end endtask
  always @(posedge clk) begin
    r = r + 1;
    if (r[0]) begin n = n + 2; m = m ^ r; end else begin m = m + r; end
    for (i = 0; i < 3; i = i + 1) begin m = m + i; if (m > 1000) m = m - 999; end
    @(posedge clk);
    bump;
    if (r == 20) begin $display("r20 n=%0d m=%0d", n, m); end
    if (r > 30) begin $display("done n=%0d m=%0d", n, m); $finish; end
    repeat (2) @(posedge clk);
    while (m[0]) begin m = m >> 1; end
  end
endmodule
