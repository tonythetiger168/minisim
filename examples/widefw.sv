// Wide signals the comb logic writes from words (-2state-only): a memory
// read port (the element in place), a {0, x} << n table and a wide xor
// (compared word by word, a Val built only on a change).
module widefw;
  logic clk = 0, rst = 1;
  logic [99:0] mem [0:7];
  logic [2:0] wa, ra;
  logic [99:0] wd, rd, mix;
  logic [3:0] src;
  logic [2:0] op;
  logic [299:0] tbl;
  logic [31:0] acc;
  always_ff @(posedge clk)
    if (rst) begin wa <= 0; ra <= 3; wd <= 100'h1; src <= 0; op <= 1; for (int i = 0; i < 8; i++) mem[i] <= 0; end
    else begin
      mem[wa] <= wd;
      wa <= wa + 3'd1;
      if (wa[0]) ra <= ra + 3'd5;
      wd <= {wd[98:0], wd[99] ^ wd[61]} ^ {acc, acc[3:0], acc, acc};
      src <= src + {3'd0, acc[0]} + 4'd1;
      op <= op ^ acc[2:0];
    end
  assign rd = mem[ra];
  assign tbl = {297'd0, op} << {src, 4'd0};
  assign mix = rd ^ wd;
  function automatic logic [31:0] fold(input logic [299:0] v);
    logic [31:0] f = 0;
    for (int i = 0; i < 300; i += 32) f ^= 32'(v >> i);
    return f;
  endfunction
  always_ff @(posedge clk)
    if (rst) acc <= 0;
    else acc <= {acc[30:0], acc[31]} ^ fold({200'd0, mix}) ^ fold(tbl);
  always #5 clk = ~clk;
  initial begin
    repeat (3) @(posedge clk);
    rst <= 0;
    repeat (200) @(posedge clk);
    $display("acc=%h rd=%h", acc, rd);
    $finish;
  end
endmodule
