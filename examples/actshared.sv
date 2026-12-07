module split(input bit clk, input bit srcA,srcB, output logic [1:0] watch);
  bit a=0,b=0;
  logic [1:0] joined;
  logic [1:0] observed;
  always @(posedge clk) begin a <= srcA; b <= srcB; end
`ifdef ACTSHARED_UNIQUE
  always_comb joined = {b,a};
`else
  // Disjoint writers in two comb chunks; both use the same private signal.
  always_comb joined[0] = a;
  always_comb joined[1] = b;
`endif
  always_comb observed = {joined[1],joined[0]} ^ 2'b10;
  always @(negedge clk) watch <= observed;
endmodule
module tb;
  bit clk=0, a=0,b=0;
  wire [1:0] watch;
  split dut(.clk(clk),.srcA(a),.srcB(b),.watch(watch));
  int unsigned seed=2026120717;
  initial begin
    for (int i=0;i<128;i++) begin
      seed=seed*1664525+1013904223;
      a=seed[18]; b=seed[27];
      #2 clk=1; #2 clk=0; #2;
      if (watch !== ({b,a} ^ 2'b10)) $fatal(1,"watch mismatch i=%0d got=%b expected=%b",i,watch,({b,a} ^ 2'b10));
      $display("%0d %b",i,watch);
    end
    $display("split fixture PASS cases=128 seed=2026120717");
    $finish;
  end
endmodule
