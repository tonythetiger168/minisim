// Combinational loops that call functions, and loops of more than 64 trips:
// -compile unrolls them so the block joins the comb pass. The printed hash
// must equal the interpreter's.
module unroll_calls;
  localparam int W = 120;
  function automatic int lzc(logic [W-1:0] v);       // loop in a callee, 120 trips
    int n;
    n = W;
    for (int i = 0; i < W; i++) if (v[i]) n = W - 1 - i;
    return n;
  endfunction
  function automatic logic [7:0] sq(logic [7:0] x);
    return x * x + 8'd3;
  endfunction

  logic [W-1:0] a;
  logic [7:0]   b [4];
  int           lz, lz2;
  logic [7:0]   acc;
  logic [7:0]   r [4];

  always_comb begin
    lz  = lzc(a);
    lz2 = 0;
    for (int i = 0; i < W; i++) if (a[i]) lz2 = W - 1 - i;   // 120 trips in the block itself
    acc = '0;
    for (int k = 0; k < 4; k++) begin                       // a call in the loop body
      r[k] = sq(b[k] ^ 8'(k));
      acc  = acc + r[k];
    end
  end

  logic clk = 0;
  logic [31:0] h = 32'h1;
  always #5 clk = ~clk;
  always_ff @(posedge clk) h <= {h[30:0], h[31]} ^ 32'(lz) ^ (32'(lz2) << 8) ^ (32'(acc) << 16) ^ 32'(r[3]);

  logic [31:0] x = 32'h2468ace1;
  function automatic logic [31:0] nx(logic [31:0] v);   // xorshift32
    v ^= v << 13; v ^= v >> 17; v ^= v << 5;
    return v;
  endfunction
  initial begin
    a = '0; foreach (b[i]) b[i] = '0;
    for (int t = 0; t < 300; t++) begin
      @(negedge clk);
      x = nx(x); a[31:0] = x; x = nx(x); a[63:32] = x; x = nx(x); a[95:64] = x; x = nx(x); a[119:96] = x[23:0];
      x = nx(x); a = a >> (x % 120);
      foreach (b[i]) begin x = nx(x); b[i] = x[7:0]; end
    end
    $display("h=%08h lz=%0d lz2=%0d", h, lz, lz2);
    $finish;
  end
endmodule
