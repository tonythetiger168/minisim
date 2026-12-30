// msim -fork-runs (tests/msim_fork_runs.cmake): a shared start up to a
// $save at time 995, then each forked run reads its own plusargs.
module top;
  logic clk = 0;
  int cnt = 0, boot = 0;
  always #5 clk = ~clk;
  always @(posedge clk) cnt <= cnt + 1;
  initial begin
    string name;
    int n;
    repeat (100) @(posedge clk);
    boot = 42;
    $display("boot done at %0t", $time);
    $save("boot.chk");
    if (!$value$plusargs("TEST=%s", name)) name = "none";
    if (!$value$plusargs("N=%d", n)) n = 1;
    repeat (n) @(posedge clk);
    $display("test %s cnt=%0d boot=%0d r=%0d at %0t", name, cnt, boot, $urandom % 1000, $time);
    if (name == "bad") $fatal(1, "bad test");
    $finish;
  end
endmodule
