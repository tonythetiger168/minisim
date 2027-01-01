// Loop unrolling at its limits under -compile: trip counts around the
// clocked (64) and comb (256) limits, the instruction cap, nested calls,
// break / continue, the loop variable passed to output / inout / ref
// arguments, a callee with side effects and the final value of a loop
// variable declared outside the loop. Each case is checked against an
// oracle computed in plain code, and every value is printed, so the
// interpreter, -compile and -2state-only must print the same lines.
module unroll_bounds;
  logic clk = 0;
  always #5 clk = ~clk;
  logic [7:0] seed;

  // ---- clocked: 63 / 64 / 65 trips
  logic [7:0] q63 [63], q64 [64], q65 [65];
  always_ff @(posedge clk) for (int i = 0; i < 63; i++) q63[i] <= seed + 8'(i * 3);
  always_ff @(posedge clk) for (int i = 0; i < 64; i++) q64[i] <= seed ^ 8'(i * 5);
  always_ff @(posedge clk) for (int i = 0; i < 65; i++) q65[i] <= seed - 8'(i * 7);

  // ---- comb: 255 / 256 / 257 trips, one bit per iteration
  logic [256:0] c255, c256, c257;
  always_comb begin c255 = '0; for (int i = 0; i < 255; i++) c255[i] = seed[i % 8] ^ i[0]; end
  always_comb begin c256 = '0; for (int i = 0; i < 256; i++) c256[i] = seed[i % 8] ^ i[1]; end
  always_comb begin c257 = '0; for (int i = 0; i < 257; i++) c257[i] = seed[i % 8] ^ i[2]; end

  // ---- the instruction cap: a large body, 200 trips
  logic [15:0] big;
  always_comb begin
    big = '0;
    for (int i = 0; i < 200; i++) begin
      big = big + 16'(seed) * 16'(i); big = big ^ (big << 1); big = big + 16'(i);
      big = big ^ (big >> 3); big = big + 16'(seed ^ 8'(i)); big = big - 16'(i * 2);
      big = big ^ 16'(i << 4); big = big + 16'(seed[3:0]); big = big ^ (big >> 5);
      big = big + 16'(i); big = big ^ 16'h5a5a; big = big + 16'(seed);
      big = big ^ (big << 2); big = big + 16'(i * 3); big = big ^ 16'(seed << 1);
      big = big + 16'h0101; big = big ^ (big >> 7); big = big + 16'(i ^ 5);
      big = big ^ 16'(seed + 8'(i)); big = big + 16'(i & 7); big = big ^ (big << 3);
      big = big + 16'(seed[7:4]); big = big ^ 16'(i | 1); big = big + 16'h0f0f;
    end
  end

  // ---- nested calls, break / continue, final index, side effects
  function automatic logic [7:0] inner(logic [7:0] x, int k);
    return x * 8'(k + 1) + 8'(k);
  endfunction
  function automatic logic [7:0] outer(logic [7:0] x, int k);
    return inner(x, k) ^ inner(x + 8'd1, k + 2);
  endfunction
  logic [7:0] nest [8];
  logic [7:0] brk, cnt;
  int         fin;
  int         calls;
  logic [7:0] tally;
  function automatic logic [7:0] bump(logic [7:0] x);
    calls++;                                     // a side effect: a module variable
    return x + 8'(calls);
  endfunction
  always_comb begin
    for (int k = 0; k < 8; k++) nest[k] = outer(seed, k);
    brk = '0; cnt = '0;
    for (int k = 0; k < 40; k++) begin
      if (k % 3 == 0) continue;
      if (k == 29) break;
      brk = brk + 8'(k); cnt++;
    end
    for (fin = 0; fin < 13; fin++)               // the final value is visible after the loop
      ;
  end
  always_ff @(posedge clk) begin
    calls = 0;
    tally = '0;
    for (int k = 0; k < 6; k++) tally = tally ^ bump(seed + 8'(k));
  end

  // ---- the loop variable passed to output / inout / ref arguments
  function automatic void get(input int k, output logic [7:0] y);
    y = 8'(k * 9) ^ seed;
  endfunction
  function automatic void addin(inout logic [7:0] y, input int k);
    y = y + 8'(k);
  endfunction
  function automatic void addref(ref logic [7:0] y, input int k);
    y = y ^ 8'(k << 1);
  endfunction
  logic [7:0] go [5], gi, gr;
  always_comb begin
    gi = seed;
    for (int k = 0; k < 5; k++) begin
      get(k, go[k]);
      addin(gi, k);
    end
  end
  always_ff @(posedge clk) begin gr = seed; for (int k = 0; k < 5; k++) addref(gr, k); end

  // ---- the oracle
  int bad = 0;
  task automatic chk(string what, logic [255:0] got, logic [255:0] want);
    if (got !== want) begin bad++; $display("MISMATCH %s got %h want %h", what, got, want); end
  endtask
  initial begin
    for (int t = 0; t < 4; t++) begin
      seed = 8'h3c + 8'(t * 37);
      @(posedge clk); #1;
      $write("t=%0d q:", t);
      for (int i = 0; i < 63; i++) begin chk("q63", q63[i], 8'(seed + 8'(i * 3))); $write(" %h", q63[i]); end
      for (int i = 0; i < 64; i++) begin chk("q64", q64[i], 8'(seed ^ 8'(i * 5))); $write(" %h", q64[i]); end
      for (int i = 0; i < 65; i++) begin chk("q65", q65[i], 8'(seed - 8'(i * 7))); $write(" %h", q65[i]); end
      $display("");
      begin
        logic [256:0] w255, w256, w257;
        logic [15:0]  wb;
        logic [7:0]   wn, wbrk, wcnt, wt;
        w255 = '0; w256 = '0; w257 = '0;
        for (int i = 0; i < 257; i++) begin
          if (i < 255) w255[i] = seed[i % 8] ^ i[0];
          if (i < 256) w256[i] = seed[i % 8] ^ i[1];
          w257[i] = seed[i % 8] ^ i[2];
        end
        chk("c255", c255[255:0], w255[255:0]); chk("c255top", c255[256], w255[256]);
        chk("c256", c256[255:0], w256[255:0]); chk("c256top", c256[256], w256[256]);
        chk("c257", c257[255:0], w257[255:0]); chk("c257top", c257[256], w257[256]);
        $display("t=%0d c255=%h c256=%h c257=%h", t, c255, c256, c257);
        wb = '0;
        for (int i = 0; i < 200; i++) begin
          wb = wb + 16'(seed) * 16'(i); wb = wb ^ (wb << 1); wb = wb + 16'(i);
          wb = wb ^ (wb >> 3); wb = wb + 16'(seed ^ 8'(i)); wb = wb - 16'(i * 2);
          wb = wb ^ 16'(i << 4); wb = wb + 16'(seed[3:0]); wb = wb ^ (wb >> 5);
          wb = wb + 16'(i); wb = wb ^ 16'h5a5a; wb = wb + 16'(seed);
          wb = wb ^ (wb << 2); wb = wb + 16'(i * 3); wb = wb ^ 16'(seed << 1);
          wb = wb + 16'h0101; wb = wb ^ (wb >> 7); wb = wb + 16'(i ^ 5);
          wb = wb ^ 16'(seed + 8'(i)); wb = wb + 16'(i & 7); wb = wb ^ (wb << 3);
          wb = wb + 16'(seed[7:4]); wb = wb ^ 16'(i | 1); wb = wb + 16'h0f0f;
        end
        chk("big", big, wb);
        for (int k = 0; k < 8; k++) begin
          wn = (seed * 8'(k + 1) + 8'(k)) ^ ((seed + 8'd1) * 8'(k + 3) + 8'(k + 2));
          chk("nest", nest[k], wn);
        end
        wbrk = 0; wcnt = 0;
        for (int k = 0; k < 29; k++) if (k % 3 != 0) begin wbrk += 8'(k); wcnt++; end
        chk("brk", brk, wbrk); chk("cnt", cnt, wcnt); chk("fin", fin, 13);
        wt = 0;
        for (int k = 0; k < 6; k++) wt = wt ^ (seed + 8'(k) + 8'(k + 1));
        chk("tally", tally, wt); chk("calls", calls, 6);
        for (int k = 0; k < 5; k++) chk("go", go[k], 8'(k * 9) ^ seed);
        chk("gi", gi, seed + 8'd10); chk("gr", gr, seed ^ 8'd8);
        $display("t=%0d big=%h nest=%h %h %h %h %h %h %h %h brk=%h cnt=%0d fin=%0d tally=%h calls=%0d go=%h %h %h %h %h gi=%h gr=%h",
                 t, big, nest[0], nest[1], nest[2], nest[3], nest[4], nest[5], nest[6], nest[7], brk, cnt, fin, tally, calls,
                 go[0], go[1], go[2], go[3], go[4], gi, gr);
      end
    end
    $display("bad=%0d", bad);
    $finish;
  end
endmodule
