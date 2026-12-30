// Failure snapshots (tests/msim_fail_snapshot.cmake): a C model asks for a
// snapshot at cnt 200 and fails the run at cnt 300; with +fatal the run
// ends in $fatal at cnt 300 instead, and with +pass it passes.
module top;
  import "DPI-C" function void model_step(int cnt, int fail);
  logic clk = 0;
  int cnt = 0;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    cnt <= cnt + 1;
    model_step(cnt, !$test$plusargs("pass") && !$test$plusargs("fatal"));
    if (cnt == 300 && $test$plusargs("fatal")) $fatal(1, "cnt reached 300");
    if (cnt == 400) $finish;
  end
endmodule
