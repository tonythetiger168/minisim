// A net built by a chain of part assigns, each reading the part below it
// (OpenC910's PLIC read data: t[k][5*(m+1)+:5] = t[k][5*m+:5] | ...). A part
// assign that reads only other parts of its net does not feed itself, so it
// runs once, and the net's drivers merge into plain bit writes. A Gray
// decoder that reads its own bits still settles one bit per pass.
module selfchain;
  localparam P = 5, N = 8;
  reg clk = 0;
  reg [N-1:0] sel = 8'h35;
  reg [N*P-1:0] prio = 40'h123456789a;
  wire [(N+1)*P-1:0] t[1:0];
  genvar k, m;
  generate for (k = 0; k < 2; k = k + 1) begin : G
    assign t[k][P-1:0] = {P{1'b0}};
    for (m = 0; m < N; m = m + 1) begin : M
      assign t[k][P*(m+1)+:P] = t[k][P*m+:P] | ({P{sel[m] ^ k[0]}} & prio[P*m+:P]);
    end
  end endgenerate
  // Gray to binary: b[i] = b[i+1] ^ g[i], through the part's own bits.
  reg [7:0] g = 8'h5a;
  wire [8:0] b;
  assign b[8] = 1'b0;
  assign b[7:0] = b[8:1] ^ g;
  reg [31:0] acc = 0;
  integer n;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    sel <= {sel[6:0], sel[7] ^ sel[5]};
    prio <= {prio[38:0], prio[39] ^ prio[3]};
    g <= g + 8'd37;
    acc <= acc * 3 + t[0][P*N+:P] + (t[1][P*N+:P] << 7) + (b << 12);
  end
  initial begin
    for (n = 0; n < 100; n = n + 1) @(posedge clk);
    #1 $display("acc=%0d t0=%h t1=%h b=%h", acc, t[0], t[1], b);
    $finish;
  end
endmodule
