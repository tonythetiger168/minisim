// Latch clock gates (always @(rclk or en) if (!rclk) q = en; gclk = q & rclk),
// one under another: msim -compile puts all three gated clocks in clk's group
// (codegen.hpp clock gates) and runs each process only when every enable up
// its chain is not 0.
module clken_buf (clk, rclk, enb_l, tmb_l);
output clk; input rclk, enb_l, tmb_l; reg clken;
  always @ (rclk or enb_l or tmb_l)
    if (!rclk) clken = !enb_l | !tmb_l;
  assign clk = clken & rclk;
endmodule
module unit(input rclk, input en, output reg [7:0] q);
  wire clk;
  clken_buf cb(.clk(clk), .rclk(rclk), .enb_l(~en), .tmb_l(1'b1));
  initial q = 0;
  always @(posedge clk) q <= q + 1;
endmodule
module tile(input clk, input ten, input [1:0] en, output [7:0] q0, output [7:0] q1, output reg [7:0] t);
  wire gclk;
  clken_buf tg(.clk(gclk), .rclk(clk), .enb_l(~ten), .tmb_l(1'b1));
  initial t = 0;
  always @(posedge gclk) t <= t + 1;
  unit u0(.rclk(gclk), .en(en[0]), .q(q0));
  unit u1(.rclk(gclk), .en(en[1]), .q(q1));
endmodule
module icglatch;
  reg clk = 0; always #5 clk = ~clk;
  reg ten = 0; reg [1:0] en = 0; integer i;
  wire [7:0] q0, q1, t;
  tile tl(.clk(clk), .ten(ten), .en(en), .q0(q0), .q1(q1), .t(t));
  initial begin for (i = 0; i < 40; i = i + 1) begin #7 en = $random; #3 ten = $random; end $display("%0d %0d %0d", q0, q1, t); $finish; end
endmodule
