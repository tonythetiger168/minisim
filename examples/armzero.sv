// An `always @(a or b)` block whose inputs are private wires of the cycle
// domain that are 0 from the first clock edge on. In 4-state the wires
// change from X to 0 at that edge and wake the block, so y is 3. Under
// -2state-only the wires start at 0: the block must still run once
// (codegen.hpp ARMX), or y stays 0 (OpenC910 ct_idu_ir_ctrl: its
// dispatch selects stayed 0, the first instruction was decoded illegal).
module armsub(input [3:0] r, output reg [1:0] y);
  wire a = r[0] && r[1];
  wire b = r[2] && !r[3];
  always @(a or b) begin
    if (a) y = 2'd0; else if (b) y = 2'd1; else y = 2'd3;
  end
endmodule
module armzero;
  reg clk = 0; always #5 clk = ~clk;
  reg [3:0] r; wire [1:0] y; reg [7:0] cyc = 0; reg [15:0] chk = 0;
  armsub s(.r(r), .y(y));
  always @(posedge clk) begin cyc <= cyc + 1; r <= (cyc > 10) ? cyc[3:0] : 4'd0; chk <= (cyc < 2) ? 16'd0 : chk * 3 + y; end
  always @(posedge clk) if (cyc == 20) begin $display("chk=%0d y=%0d", chk, y); $finish; end
endmodule
