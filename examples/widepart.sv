// A wide part of a wider signal (-2state-only): BOOM's TileLink monitors
// slice [4159:0] out of 16387-bit source tables. The part is read from the
// table's words in place, also at an odd offset and width.
module widepart;
  logic clk = 0, rst = 1;
  logic [4159:0] infl;
  logic [4193:0] odd;
  logic [16386:0] setT;
  logic [16386:0] clrT;
  logic a, d;
  logic [5:0] src;
  logic [31:0] acc;
  assign setT = {16387'd0, 4'h9} << {src, 2'b0};
  assign clrT = {16387'd0, 4'hf} << {src + 6'd3, 2'b0};
  always_ff @(posedge clk)
    if (rst) begin infl <= 0; odd <= 0; a <= 0; d <= 0; src <= 0; acc <= 0; end
    else begin
      infl <= (infl | (a ? setT[4159:0] : 4160'h0)) & ~(d ? clrT[4159:0] : 4160'h0);
      odd <= odd ^ setT[4200:7];
      a <= ~a; d <= src[0]; src <= src + 6'd5;
      acc <= acc ^ infl[31:0] ^ infl[4159:4128] ^ odd[31:0] ^ odd[4193:4162];
    end
  always #5 clk = ~clk;
  initial begin repeat (3) @(posedge clk); rst <= 0; repeat (100) @(posedge clk); $display("acc=%h", acc); $finish; end
endmodule
