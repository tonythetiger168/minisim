// Inlined function calls in always_comb blocks that msim splits into a
// slice per output: a loop of calls (unrolled, one copy of the function's
// locals for every call) and a case setting two outputs. Each slice
// recomputes the locals it reads, and gets its own copy of them, so they
// can be private (-2state-only). The hash must equal the interpreter's.
module splittemp;
  function automatic logic [19:0] sat(input logic [21:0] v);
    logic [19:0] res;
    if ($signed(v) > $signed(22'h1ffc0)) res = 20'h1ffc0;
    else if ($signed(v) < $signed(22'h3e0040)) res = 20'he0040;
    else res = v[19:0];
    return res;
  endfunction
  logic clk = 0;
  logic [1:0] op;
  logic [21:0] a, b;
  logic [19:0] x, y;
  logic [19:0] dx [4];
  logic [19:0] dy;
  always_comb begin   // a loop of calls: one copy of the locals for all of them
    dy = sat(a - {b[15:0], 6'b0});
    for (int l = 0; l < 4; l++) dx[l] = sat(b - {14'(l) + a[13:0], 8'b0});
  end
  always_comb begin
    x = '0; y = '0;
    case (op)
      2'd0: begin x = sat(a - b); y = sat(a + b); end
      2'd1: x = sat(a ^ b);
      2'd2: y = sat(b - a);
      default: if (sat(a)[3]) x = sat(b); else y = sat(b) ^ 20'h5;
    endcase
  end
  logic [31:0] h = 0, r = 32'h1234567;
  always @(posedge clk) h <= {h[26:0], h[31:27]} ^ {12'b0, x} ^ {y, 12'b0} ^ {dx[0][19:4], dx[1][19:4]} ^ {dx[2], 12'b0} ^ {12'b0, dx[3] ^ dy};
  initial begin
    for (int k = 0; k < 400; k++) begin
      r = r ^ (r << 13); r = r ^ (r >> 17); r = r ^ (r << 5);
      op = r[1:0]; a = 22'(r >> 3); b = 22'(r >> 9) ^ 22'(k);
      #1 clk = 1; #1 clk = 0;
    end
    $display("h=%08h", h);
    $finish;
  end
endmodule
