// An array whose elements are copies of registers, read at a run-time
// index, in a design compiled twice: $countones of a private vector reads
// it through S.sigs, so codegen goes round again and the first pass puts
// back the refs it rewrote. It once also kept the stand-in refs an array
// read names its elements with, which live on the stack (heap corruption
// in ~Codegen; AddressSanitizer: stack-use-after-return).
module undo_arr;
  logic clk = 0;
  logic [7:0] d = 8'h11;
  logic [7:0] w0 = 0, w1 = 0, w2 = 0, w3 = 0;
  always @(posedge clk) begin w0 <= d; w1 <= w0 + 1; w2 <= w1 ^ 8'h5a; w3 <= w2 - d; end
  logic [7:0] mem [4];
  always_comb begin mem[0] = w0; mem[1] = w1; mem[2] = w2; mem[3] = w3; end
  logic [1:0] i = 0;
  logic [7:0] q;
  undo_pick u (.m(mem), .i(i), .q(q));
  logic [7:0] t = 0;
  logic [3:0] ev;
  assign ev = {q[7], q[5], w1[0], w3[2]};
  always @(posedge clk) t <= t + q + 8'($countones(ev));
  logic [31:0] h = 0;
  always @(posedge clk) h <= {h[23:0], h[31:24]} ^ {16'b0, t, q};
  initial begin
    for (int k = 0; k < 40; k++) begin
      i = 2'(k * 5); d = 8'(d * 3 + k);
      #1 clk = 1; #1 clk = 0;
    end
    $display("h=%08h", h);
    $finish;
  end
endmodule

module undo_pick (input logic [7:0] m [4], input logic [1:0] i, output logic [7:0] q);
  always_comb q = m[i];
endmodule
