// Plain tasks of one process that differ only in the signals they touch
// (OpenPiton's per-tile reset tasks in cmp_top's monitors) share one
// function in -compile (codegen.hpp shareFlat), each called with its own
// signal distances; the output is the same as the interpreter's.
module tile(input clk);
  reg [7:0] cnt = 0;
  reg [3:0] st = 0;
  reg [63:0] wide = 0;
  integer seen = 0;
  always @(posedge clk) begin cnt <= cnt + 1; st <= st ^ cnt[3:0]; wide <= {wide[62:0], cnt[0]}; end
  initial forever begin @(cnt or st or wide); seen = seen + 1; end   // waits on them: kernel signals
endmodule
module flatshare;
  reg clk = 0, rst = 1;
  always #5 clk = ~clk;
  tile t0(clk), t1(clk), t2(clk);
  task rst0; begin t0.cnt = 8'h10; t0.st = 4'h1; t0.wide = 64'h0123456789abcdef; if (t0.cnt == 8'h10) $display("tile0 reset cnt=%0d", t0.cnt); end endtask
  task rst1; begin t1.cnt = 8'h10; t1.st = 4'h1; t1.wide = 64'h0123456789abcdef; if (t1.cnt == 8'h10) $display("tile1 reset cnt=%0d", t1.cnt); end endtask
  task rst2; begin t2.cnt = 8'h10; t2.st = 4'h1; t2.wide = 64'h0123456789abcdef; if (t2.cnt == 8'h10) $display("tile2 reset cnt=%0d", t2.cnt); end endtask
  always @(posedge clk) begin
    if (rst) begin rst0; rst1; rst2; end
  end
  initial begin
    #23 rst = 0;
    #100 $display("t0 %h %h %h", t0.cnt, t0.st, t0.wide);
    $display("t1 %h %h %h", t1.cnt, t1.st, t1.wide);
    $display("t2 %h %h %h", t2.cnt, t2.st, t2.wide);
    $display("seen %0d %0d %0d", t0.seen, t1.seen, t2.seen);
    $finish;
  end
endmodule
