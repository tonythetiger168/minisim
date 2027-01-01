// An always_comb with loops of its own around a function call, and fields
// of packed structs picked at run time from a packed array: a 4-port
// oldest-first issue picker over 16 entries. msim -compile inlines the call
// into the block (so it becomes a comb function, not a process) and reads
// issue_uop[q].id in place. The hash must equal the interpreter's.
module loopcall_pick;
  typedef struct packed { logic [15:0] id; logic [44:0] pay; } uop_t;   // 61 bits
  localparam int NP = 4, D = 16;
  function automatic logic older(input logic [15:0] a, input logic [15:0] b);
    return $signed(a - b) < 0;
  endfunction
  uop_t entry [D];
  logic [NP-1:0][D-1:0] cand;
  logic [NP-1:0] issue_valid;
  uop_t [NP-1:0] issue_uop;
  always_comb begin
    for (int p = 0; p < NP; p++) begin
      issue_valid[p] = 1'b0; issue_uop[p] = '0;
      for (int i = 0; i < D; i++) begin
        automatic logic oldest = 1'b1;
        for (int j = 0; j < D; j++) begin
          automatic logic j_granted = 1'b0;
          for (int q = 0; q < p; q++)
            if (issue_valid[q] && issue_uop[q].id == entry[j].id) j_granted = 1'b1;
          if (cand[p][j] && !j_granted && older(entry[j].id, entry[i].id)) oldest = 1'b0;
        end
        for (int q = 0; q < p; q++)
          if (issue_valid[q] && issue_uop[q].id == entry[i].id) oldest = 1'b0;
        if (cand[p][i] && oldest && !issue_valid[p]) begin
          issue_valid[p] = 1'b1;
          issue_uop[p]   = entry[i];
        end
      end
    end
  end
  logic [31:0] x = 32'h2468ace1;
  function automatic logic [31:0] nx(logic [31:0] q);
    q ^= q << 13; q ^= q >> 17; q ^= q << 5;
    return q;
  endfunction
  logic [31:0] h = 0;
  int picks = 0;
  initial begin
    foreach (entry[i]) entry[i] = '0;
    cand = '0;
    repeat (300) begin
      #1;
      for (int i = 0; i < D; i++) begin
        x = nx(x);
        entry[i].id = 16'(x[15:0] ^ 16'(i * 4099));   // distinct enough, wraps around
        entry[i].pay = {13'(i), x};
      end
      x = nx(x); cand[0] = x[15:0]; cand[1] = x[31:16];
      x = nx(x); cand[2] = x[15:0]; cand[3] = x[31:16] | x[15:0];
      #1;
      for (int p = 0; p < NP; p++) begin
        h = {h[30:0], h[31]} ^ {15'(p), issue_valid[p], issue_uop[p].id} ^ issue_uop[p].pay[31:0];
        picks += issue_valid[p];
      end
    end
    $display("h=%08h picks=%0d", h, picks);
    $finish;
  end
endmodule
