// Oldest-first pick over a queue of wide packed entries: nested loops whose
// conditions read a field of a run-time-chosen entry (iu[q].id, x[i*W +: W]
// [hi:lo]) and a bit of a run-time-chosen word. Some selects fall outside
// their vector on purpose (q up to 4 on [3:0], k past the queue).
module dyn_field_pick;
  typedef struct packed { logic [80:0] a; logic [15:0] id; logic [40:0] b; } u_t;
  localparam int D = 16, P = 4;
  logic clk = 0;
  u_t entry [D];
  u_t [P-1:0] iu;
  logic [P-1:0] iv;
  logic [D-1:0] cand [P];
  logic [159:0] wide;
  logic [15:0] far, down;
  function automatic logic older(logic [15:0] a, logic [15:0] b); return $signed(a - b) < 0; endfunction
  always_comb begin
    for (int p = 0; p < P; p++) begin
      iv[p] = 1'b0; iu[p] = '0;
      for (int i = 0; i < D; i++) begin
        automatic logic oldest = 1'b1;
        for (int j = 0; j < D; j++) begin
          automatic logic g = 1'b0;
          for (int q = 0; q < p; q++)
            if (iv[q] && iu[q].id == entry[j].id) g = 1'b1;
          if (cand[p][j] && !g && older(entry[j].id, entry[i].id)) oldest = 1'b0;
        end
        for (int q = 0; q <= p; q++)   // q == p: not yet chosen; q == 4: outside iu
          if (q != p && iv[q] && iu[q].id == entry[i].id) oldest = 1'b0;
        if (cand[p][i] && oldest && !iv[p]) begin iv[p] = 1'b1; iu[p] = entry[i]; end
      end
    end
  end
  typedef struct packed { logic [18:0] hi; logic [15:0] f; logic [4:0] lo; } w_t;
  w_t [3:0] wq;
  assign wq = wide[159:0];
  always_comb begin
    far = '0; down = '0;
    for (int k = 0; k < 6; k++) begin
      if (iu[k].id[0]) far = far + iu[k].id;               // k 4, 5: outside iu
      if (wq[k].f != 0) down = down ^ wq[k].f;             // k 4, 5: outside wq
      if (wide[k * 30 +: 16] > 16'h7fff) down = down + 1;  // part out of wide for k 5: x
    end
  end
  int n = 0; logic [31:0] h = 0;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    n <= n + 1;
    for (int k = 0; k < D; k++) begin
      entry[k] <= {81'(n * 977 + k * 131), 16'(n * 16 + ((k * 7 + n) & 15)), 41'(k * n)};
    end
    for (int p = 0; p < P; p++) cand[p] <= 16'(n * 40503 + p * 2654435761);
    wide <= {160{1'b1}} ^ (160'(n) << (n % 100)) ^ 160'(n * 12345);
    h <= h * 33 + iu[0].id + iu[1].id * 3 + iu[2].id * 7 + iu[3].id * 11 + iv + far + down;
    if (n == 200) begin $display("h=%h iv=%b far=%h down=%h", h, iv, far, down); $finish; end
  end
endmodule
