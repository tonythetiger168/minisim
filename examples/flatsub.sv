// Tasks that never wait run as plain functions in -compile (codegen.hpp
// emitProc flat bodies); one that waits stays in the coroutine. A $finish
// inside a plain one ends the process.
module flatsub;
  reg clk = 0;
  reg [7:0] a = 0, b = 0;
  integer n = 0;
  always #5 clk = ~clk;
  task inc(input [7:0] d);      // never waits: plain function
    begin a = a + d; n = n + 1; end
  endtask
  task twice(input [7:0] d);    // calls a flat task: flat too
    begin inc(d); inc(d); if (a > 200) begin $display("big %0d", a); end end
  endtask
  task waitinc;                 // waits: stays in the coroutine
    begin @(posedge clk); twice(3); b = b + 1; end
  endtask
  task stop;                    // $finish in a flat task
    begin $display("stop a=%0d b=%0d n=%0d", a, b, n); $finish; end
  endtask
  initial begin
    twice(1);
    $display("t=%0t a=%0d", $time, a);
    repeat (40) begin waitinc; inc(2); end
    $display("t=%0t a=%0d b=%0d", $time, a, b);
    stop;
    $display("not reached");
  end
endmodule
