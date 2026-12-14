// A register written through a part select that covers all of its bits
// (r[2:0] <= v for a 3-bit r, the C910 style): the same as a whole write.
// The compiled model stores it at the NBA, not through a commit list; the
// hold branch reads it back, and a narrower part write (lo) stays a part.
module fullpart;
  reg clk = 0, rst = 1;
  reg [2:0] r;
  reg [7:0] q;
  reg [3:0] lo;
  reg [31:0] chk;
  wire [2:0] ro = r;
  wire [7:0] qo = q;
  wire [3:0] loo = lo;
  wire [31:0] co = chk;
  integer n;
  always #5 clk = ~clk;
  always @(posedge clk)
    if (rst) begin q[7:0] <= 8'h11; r[2:0] <= 3'd0; lo[3:0] <= 4'd0; end
    else if (q[0]) begin lo[1:0] <= r[1:0]; q[7:0] <= {q[6:0], q[7]} ^ {5'd0, r}; r[2:0] <= r[2:0] + 3'd3; end
    else begin lo[3:2] <= q[3:2]; q[7:0] <= q[7:0] + 8'd7; r[2:0] <= r[2:0]; end
  always @(posedge clk)
    if (rst) chk[31:0] <= 32'd0;
    else chk[31:0] <= {chk[30:0], chk[31]} ^ {ro, qo, loo, 17'd0} ^ qo;
  // Read only by comb logic: both stored at their NBA.
  reg [5:0] a;
  reg [9:0] b;
  wire [15:0] ab = {a, b};
  always @(posedge clk)
    if (rst) begin a[5:0] <= 6'd1; b[9:0] <= 10'd3; end
    else if (b[0]) begin a[5:0] <= a[5:0] + 6'd5; b[9:0] <= {b[8:0], b[9]} ^ {4'd0, a}; end
    else begin a[5:0] <= a[5:0]; b[9:0] <= b[9:0] + 10'd11; end
  initial begin
    repeat (2) @(posedge clk);
    rst = 0;
    for (n = 0; n < 200; n = n + 1) @(posedge clk);
    #1 $display("chk=%0d r=%0d q=%0d lo=%0d ab=%0d", co, ro, qo, loo, ab);
    $finish;
  end
endmodule
