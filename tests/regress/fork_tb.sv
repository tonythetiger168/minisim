// mregress %fork: a shared start (reset) ends at $save; each test reads its
// plusargs after it, so one forked run per test and seed gives what a whole
// run prints.
module fork_tb;
  int n, acc;
  initial begin
    acc = 0;
    repeat (1000) begin #1 acc = acc + 1; end   // the shared start
    $display("reset done acc=%0d", acc);
    $save("/dev/null");   // the checkpoint itself is not needed here
    if (!$value$plusargs("N=%d", n)) n = 0;
    acc = acc + n;
    $display("n=%0d acc=%0d r=%0d", n, acc, $urandom % 1000);
    if (n == 9) $fatal(1, "n=9 is the failing test");
    $finish;
  end
endmodule
