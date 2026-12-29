// 4-state only: a clocked block's working value written at an unknown or
// out-of-range position. IEEE 1800-2023 11.5.1: a write to a bit-select or
// part-select whose index has x or z bits, or lies outside the vector, does
// nothing; a read at such an index gives x.
module seqtmp_bidx_x;
  logic clk = 0, rst_n = 0;
  always #5 clk = ~clk;
  logic [383:0] busy;
  logic [8:0]   wi, pi, ri;
  logic         rd;
  int wakes = 0;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin busy <= '0; rd <= 1'b0; end
    else begin
      automatic logic [383:0] b = busy;
      automatic logic [7:0] a [2] = '{8'h0f, 8'hf0};
      b[wi] = 1'b1;
      b[pi +: 3] = 3'b111;
      a[wi[0]][pi[2:0]] = 1'b1;
      rd <= b[ri];
      busy <= b ^ {376'b0, a[1] ^ a[0]};
    end
  end
  always @(busy) wakes++;
  task automatic step(logic [8:0] w, logic [8:0] p, logic [8:0] r, string what);
    wi = w; pi = p; ri = r;
    @(negedge clk);
    $display("%s: ones=%0d low=%h top=%b rd=%b", what, $countones(busy), busy[15:0], busy[383:380], rd);
  endtask
  initial begin
    wi = 9'd400; pi = 9'd400; ri = 0;
    #12 rst_n = 1;
    @(negedge clk);
    step(9'd5,    9'd400, 9'd5,    "w=5 p=400 r=5");
    step(9'bx,    9'd400, 9'd5,    "w=x p=400 r=5");
    step(9'bz,    9'd400, 9'bx,    "w=z p=400 r=x");
    step(9'b1x,   9'd400, 9'd400,  "w=1x p=400 r=400");
    step(9'd383,  9'd381, 9'd383,  "w=383 p=381 r=383");
    step(9'd400,  9'bx,   9'd2,    "w=400 p=x r=2");
    step(9'd400,  9'b0z0, 9'd384,  "w=400 p=0z0 r=384");
    step(9'd511,  9'd510, 9'd511,  "w=511 p=510 r=511");
    $display("wakes=%0d", wakes);
    $finish;
  end
endmodule
