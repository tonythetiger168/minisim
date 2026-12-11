// A chain of combinational stages run by the activity pass (actQ): each
// stage's call checks its outputs in its own wrapper and marks the next
// stage (-2state-only: inline compares against the shadows).
module actchain;
  logic clk = 0, rst = 1;
  logic [7:0] r0, r1;
  logic [7:0] s1, s2, s3, s4;
  logic [31:0] acc;
  always_ff @(posedge clk)
    if (rst) begin r0 <= 8'h11; r1 <= 8'h3; end
    else begin r0 <= {r0[6:0], r0[7] ^ r0[3]}; if (r0[2:0] == 0) r1 <= r1 + 8'd7; end
  assign s1 = r0 ^ r1;
  assign s2 = {s1[3:0], s1[7:4]} + r1;
  assign s3 = (s2 > 8'h80) ? s2 - s1 : s2 ^ 8'h5a;
  assign s4 = s3 & {s1[0], s2[7:1]};
  always_ff @(posedge clk)
    if (rst) acc <= 0; else acc <= {acc[30:0], acc[31]} ^ {s4, s3, s2, s1};
  always #5 clk = ~clk;
  initial begin
    repeat (3) @(posedge clk);
    rst <= 0;
    repeat (300) @(posedge clk);
    $display("acc=%h s4=%h", acc, s4);
    $finish;
  end
endmodule
