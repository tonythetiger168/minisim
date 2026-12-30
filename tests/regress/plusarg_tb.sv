// mregress -compile build sharing (tests/regress/share.list): the tests that
// differ only in +N share one simv and still see their own +N at run time;
// +define+BIG makes another design with its own build.
module plusarg_tb;
  int n;
  logic [7:0] acc = 0;
  initial begin
    if (!$value$plusargs("N=%d", n)) n = -1;
    repeat (4) #1 acc = acc + 8'(n);
`ifdef BIG
    $display("big n=%0d acc=%0d", n, acc);
`else
    $display("n=%0d acc=%0d", n, acc);
`endif
    $finish;
  end
endmodule
