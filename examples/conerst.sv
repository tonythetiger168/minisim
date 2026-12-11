// A clock cone split by size (codegen.hpp combConeK): the clock's own
// cone (a gate and its copies) runs on every edge; the asynchronous
// reset's cone, far larger, runs only when the reset changes.
module conerst;
  logic clk = 0, rst = 1;
  logic [7:0] cnt;
  logic [79:0] mix;
  logic [15:0] acc;
  wire rst_i = rst;            // a reset copy that drives the flops' async reset
  wire gclk = clk;             // the clock's cone
  always_ff @(posedge gclk or posedge rst_i)
    if (rst_i) cnt <= 8'h3; else cnt <= cnt * 8'd5 + 8'd1;
  // Eighty comb processes read the reset: its cone is large.
  for (genvar i = 0; i < 80; i++) begin : g
    assign mix[i] = rst_i ^ cnt[i % 8] ^ cnt[(i * 3) % 8];
  end
  // Data logic that does not read the reset.
  logic [63:0] dat;
  for (genvar i = 0; i < 64; i++) begin : d
    assign dat[i] = cnt[i % 8] & cnt[(i / 8) % 8] ^ acc[i % 16];
  end
  always_ff @(posedge gclk or posedge rst_i)
    if (rst_i) acc <= 0; else acc <= {acc[14:0], acc[15]} ^ mix[15:0] ^ mix[31:16] ^ mix[79:64] ^ dat[15:0] ^ dat[63:48];
  always #5 clk = ~clk;
  initial begin
    repeat (3) @(posedge clk);
    #1 rst = 0;
    repeat (60) @(posedge clk);
    #1 rst = 1;
    #12 rst = 0;
    repeat (60) @(posedge clk);
    $display("acc=%h cnt=%h", acc, cnt);
    $finish;
  end
endmodule
