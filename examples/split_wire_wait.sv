// An always_comb split by output (far, down); down reads wq, a wire copy of
// wide, and wide itself. Merging wq into wide leaves down's wait list with
// one signal: it must wake on wide, not on a signal of the other piece.
module split_wire_wait;
  logic clk = 0;
  logic [7:0] a = 0;
  logic [31:0] wide = 0;
  logic [31:0] wq;
  assign wq = wide;
  logic [7:0] far, down;
  always_comb begin
    far = '0; down = '0;
    if (a[0]) far = a + 1; else far = a - 1;
    if (wq[3:0] != 0) down = wq[11:4]; else down = wide[19:12];
  end
  int n = 0;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    n <= n + 1;
    if (n == 3) a <= 8'h55;
    wide <= wide * 32'h0101_0103 + 32'h9e37_79b1;
    if (n > 0) $display("%0d %h %h %h", n, wide, far, down);
    if (n == 10) $finish;
  end
endmodule
