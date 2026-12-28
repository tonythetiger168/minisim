// -compile, cycle domain: an assign that calls small functions, some twice.
// Inlined calls write copies of the function's argument and result; the
// copies of one assign must run in order (they were grouped apart), and a
// second call of the same function must not overwrite the first's result
// before the assign reads it (lcall(b) | lcall(c), an 8051 core).
module fncopy_core(input logic clk, input logic rst, output logic [31:0] h);
  function f12(input [7:0] i); f12 = (i == 8'h12); endfunction
  function f02(input [7:0] i); f02 = (i == 8'h02); endfunction
  function f75(input [7:0] i); f75 = (i[7:4] == 4'h7); endfunction
  function fod(input [7:0] i); fod = i[0]; endfunction
  logic [7:0] c0, c1, c2;
  logic [2:0] fl;
  wire [7:0] ca = fl[1] ? c0 : 8'h00;
  wire [7:0] cb = fl[2] ? c1 : 8'h00;
  wire len3 = f12(ca) | f02(ca) | f75(ca);
  wire both = f12(cb) | f12(c2);          // the same function twice
  wire mix = f02(cb) & ~f02(ca) | fod(c2) & fod(cb);
  always_ff @(posedge clk or posedge rst)
    if (rst) begin c0 <= 0; c1 <= 0; c2 <= 0; fl <= 3'b001; h <= 0; end
    else begin
      c0 <= c0 * 8'd5 + 8'd3 ^ {7'd0, len3};
      c1 <= c0; c2 <= c1;
      fl <= len3 ? 3'b100 : {fl[1:0], 1'b1};
      h <= {h[30:0], h[31]} ^ {29'd0, len3, both, mix};
    end
endmodule
module fncopy;
  logic clk = 0, rst = 1;
  always #5 clk = ~clk;
  logic [31:0] h;
  fncopy_core u(.clk, .rst, .h);
  initial begin
    repeat (2) @(negedge clk); rst = 0;
    repeat (300) @(negedge clk);
    $display("h=%h", h);
    $finish;
  end
endmodule
