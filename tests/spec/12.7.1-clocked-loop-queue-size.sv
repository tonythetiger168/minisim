// IEEE 1800-2023 12.7.1, 7.10.2.1: a for or while loop in a clocked process
// whose bound is a queue's size() runs once per element: size() is read
// each pass, it is not a constant.
module top;
  logic [7:0] q [$];
  int n2;
  logic clk = 0;
  initial begin
    q.push_back(8'h3c); q.push_back(8'ha1);
    #1 clk = 1; #1 clk = 0;
    #1 q.push_back(8'h55);
    #1 clk = 1; #1 clk = 0;
    #1 $finish;
  end
  always @(negedge clk) begin : b
    int n, s, w;
    n = 0;
    for (int i = 0; i < q.size(); i++) n++;
    s = 0;
    for (int i = 0; i < q.size(); i++) s += q[i];
    n2 = 0;
    for (int i = 0; i < q.size(); i++) n2++;
    w = 0;
    while (w < q.size()) w++;
    $display("for=%0d sum=%0d static=%0d while=%0d", n, s, n2, w);
  end
endmodule
//> for=2 sum=221 static=2 while=2
//> for=3 sum=306 static=3 while=3
