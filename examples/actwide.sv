// Wide registers and nets in the activity pass (codegen.hpp actQ): one
// only the domain's commit writes, and a net only a call drives, are not
// scanned each pass (the commit lists what it wrote, a call's outputs are
// checked after it runs). One the testbench also writes stays scanned.
module actwide;
  logic clk = 0, rst = 1;
  logic [3:0] div;
  logic [199:0] w1;     // the domain's commit alone writes it
  logic [129:0] w2;     // also written by the initial block below
  logic [199:0] wn;     // a wide net driven by one assign
  logic [63:0] acc;
  always_ff @(posedge clk)
    if (rst) div <= 0; else div <= div + 1;
  // Changes once in 8 cycles: the cycles in between see the same value.
  always_ff @(posedge clk)
    if (rst) w1 <= {25{8'h1d}} ^ 200'h3; else if (div[2:0] == 3'd7) w1 <= {w1[198:0], w1[199] ^ w1[150] ^ w1[64]};
  always @(posedge clk)
    if (rst) w2 <= '0; else if (div == 4'd3) w2 <= w2 + {66'd1, 64'd3};
  assign wn = {w1[99:0], w1[199:100]} ^ {70'd0, w2};
  always_ff @(posedge clk)
    if (rst) acc <= 0;
    else acc <= {acc[62:0], acc[63]} ^ wn[63:0] ^ wn[127:64] ^ {wn[199:136], 8'h0} ^ w2[129:66];
  always #5 clk = ~clk;
  initial begin
    repeat (3) @(posedge clk);
    rst <= 0;
    repeat (150) @(posedge clk);
    #1 w2 = {2'b10, 64'h0123456789abcdef, 64'hfedcba9876543210};
    repeat (150) @(posedge clk);
    $display("acc=%h w1=%h w2=%h", acc, w1, w2);
    $finish;
  end
endmodule
