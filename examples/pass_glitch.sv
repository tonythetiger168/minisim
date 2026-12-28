// A process outside the compiled pass reads an output that the pass writes
// as a default and then its value, and writes a default and then its value
// that another part of the pass reads. No process of the design is on a
// cycle; only the pass as a whole reads what it feeds.
module pg_round(input logic [7:0] a, output logic [7:0] y, output logic f);
  always_comb begin
    y = '0; f = 1'b0;
    if (a[0]) begin y = a + 8'd3; f = 1'b1; end
    else y = a ^ 8'h5a;
  end
endmodule
module pg_lane(input logic [7:0] a, input logic [7:0] y, input logic f, output logic [7:0] r);
  function automatic int cnt(input int v);   // recursive: stays a call
    if (v <= 0) return 0;
    return 1 + cnt(v - 1);
  endfunction
  function automatic logic [7:0] spin(input logic [7:0] v);
    return v + 8'(cnt(int'(v[2:0])));
  endfunction
  always @* begin   // not always_comb: no settle check on its wait
    r = '0;
    r = spin(f ? y : a);
  end
endmodule
module pass_glitch;
  logic clk = 0;
  always #5 clk = ~clk;
  logic [7:0] a = 8'h11, y, r, q;
  logic f;
  pg_round u_round(.a(a), .y(y), .f(f));
  pg_lane  u_lane(.a(a), .y(y), .f(f), .r(r));
  logic [7:0] w;
  assign w = r ^ y;   // the pass reads the lane's output
  logic [31:0] h = 0;
  always_ff @(posedge clk) begin
    a <= a * 8'd5 + 8'd1;
    h <= {h[30:0], h[31]} ^ {24'd0, w};
  end
  initial begin
    repeat (200) @(posedge clk);
    $display("h=%h", h);
    $finish;
  end
endmodule
