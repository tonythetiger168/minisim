// A clocked block's private working value written at a run-time bit:
//   automatic logic [383:0] b = busy; ... b[tg[k]] = 1'b0; ... busy <= b;
// (a register busy table). msim makes `b` a temporary of the block, and
// event-mode code (-no-cycle) wrote it at bit 0 instead of bit tg[k].
// The hash must equal the interpreter's.
module seqtmp_bidx;
  logic clk = 0, rst_n = 0;
  always #5 clk = ~clk;
  logic [383:0] busy;
  logic [3:0]   v;
  logic [8:0]   tg [4];
  logic [1:0]   fire;
  logic [8:0]   pd [2];
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) busy <= '0;
    else begin
      automatic logic [383:0] b = busy;
      for (int k = 0; k < 4; k++) if (v[k]) b[tg[k]] = 1'b0;
      for (int i = 0; i < 2; i++) if (fire[i] && pd[i] != '0) b[pd[i]] = 1'b1;
      b[0] = 1'b0;
      busy <= b;
    end
  end
  logic [31:0] x = 32'h13579bdf;
  function automatic logic [31:0] nx(logic [31:0] q);   // xorshift32
    q ^= q << 13; q ^= q >> 17; q ^= q << 5;
    return q;
  endfunction
  logic [31:0] h = 0;
  initial begin
    v = 0; fire = 0; foreach (tg[i]) tg[i] = 0; foreach (pd[i]) pd[i] = 0;
    #12 rst_n = 1;
    repeat (200) begin
      @(negedge clk);
      x = nx(x); v = x[3:0]; fire = x[5:4];
      foreach (tg[i]) begin x = nx(x); tg[i] = 9'(x[8:0] % 384); end
      foreach (pd[i]) begin x = nx(x); pd[i] = 9'(x[8:0] % 384); end
      for (int w = 0; w < 12; w++) h = {h[30:0], h[31]} ^ busy[w*32 +: 32];
    end
    $display("h=%08h ones=%0d", h, $countones(busy));
    $finish;
  end
endmodule
