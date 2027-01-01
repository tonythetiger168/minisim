// Comb writes of a wide variable that read the variable itself (v = v << 1,
// a normalize loop; v = {v[40:0], v[81:41]}, a rotate; a self update of a
// part) in a function inlined into always_comb, so the variable is split
// into 64-bit pieces. Each new piece goes to a temporary first: no piece
// may read one already written. The hash must equal the interpreter's.
module selfpieces;
  function automatic logic [88:0] norm(input logic [81:0] m, input logic [5:0] r);
    logic [81:0] v;
    logic [6:0] n;
    v = m;
    n = 0;
    for (int i = 0; i < 8; i++)
      if (!v[81] && v != 0) begin v = v << 1; n = n + 1; end
    v = {v[40:0], v[81:41]};                  // rotate: every piece reads the other
    v[75:10] = v[75:10] ^ {v[65:0]};          // a part that reads itself across pieces
    for (int i = 0; i < 6; i++) if (r[i]) v = v >> (1 << i);   // the other direction
    return {n, v};
  endfunction
  logic clk = 0;
  logic [81:0] a;
  logic [5:0] r;
  logic [88:0] y;
  always_comb y = norm(a, r);
  logic [31:0] h = 0, s = 32'h2545f491;
  logic [88:0] yq;
  always @(posedge clk) yq <= y;
  always @(posedge clk) h <= {h[24:0], h[31:25]} ^ y[31:0] ^ y[63:32] ^ {7'b0, y[88:64]};
  initial begin
    for (int k = 0; k < 300; k++) begin
      s = s ^ (s << 13); s = s ^ (s >> 17); s = s ^ (s << 5);
      a = {s[17:0], s, s ^ 32'(k)} >> (s[4:0] * 3);
      if (k % 50 == 0) a = 0;
      r = s[10:5];
      #1 clk = 1; #1 clk = 0;
    end
    $display("h=%08h", h);
    $finish;
  end
endmodule
