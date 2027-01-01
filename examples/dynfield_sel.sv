// Fields of packed structs and nested packed arrays picked at run time,
// read in a comb block whose loop skips, breaks, and calls a function
// once or twice per pass with a loop-carried accumulator. A 61-bit
// element makes fields straddle 64-bit words; indices hit both ends,
// negative (signed) values, and part selects partly or wholly past the
// end. Every field is checked against a bit-by-bit model; a mismatch is
// fatal. +perturb flips one model bit, which must make the run fail.
module dynfield_sel;
  typedef struct packed { logic [12:0] hi; logic [31:0] lo; logic [15:0] id; } f_t;   // 61 bits
  f_t [7:0] arr;                       // element k at [61k+60 : 61k]
  logic [5:0][3:0][23:0] nest;         // strides 96 and 24
  logic signed [3:0] sel [8];          // -8 .. 7: negative is out of range
  logic [7:0] skip, stop, mode;
  logic [2:0] na [4];                  // 6 and 7 are out of range
  logic [1:0] nb [4];
  logic [4:0] nc [4];                  // 20 .. 31: part select partly / wholly out
  logic [31:0] acc;
  int cnt;
  logic [12:0] hiv [8];
  logic [31:0] lov [8];
  logic [15:0] idv [8];
  logic [23:0] nv [4];
  logic [4:0] nbit [4];
  function automatic logic [31:0] mix(logic [31:0] a, logic [31:0] b);
    return {a[26:0], a[31:27]} ^ b ^ 32'h9e3779b9;
  endfunction
  always_comb begin
    acc = 32'h1; cnt = 0;
    for (int i = 0; i < 8; i++) begin hiv[i] = '0; lov[i] = '0; idv[i] = '0; end
    for (int i = 0; i < 8; i++) begin
      if (skip[i]) continue;
      if (stop[i]) break;
      hiv[i] = arr[sel[i]].hi; lov[i] = arr[sel[i]].lo; idv[i] = arr[sel[i]].id;
      if (mode[i]) acc = mix(acc, 32'(arr[sel[i]].hi));
      else begin
        acc = mix(acc, arr[sel[i]].lo);
        acc = mix(acc, 32'(arr[sel[i]].id));
      end
      cnt++;
    end
    for (int k = 0; k < 4; k++) begin
      nv[k] = nest[na[k]][nb[k]];
      nbit[k] = nest[na[k]][nb[k]][nc[k] +: 5];
    end
  end

  // The model: whole flattened vectors, one bit select per bit.
  bit perturb;
  function automatic logic [63:0] fbits(logic [487:0] f, int s, int off, int w);
    logic [63:0] r = '0;
    if (s < 0 || s > 7) begin for (int k = 0; k < w; k++) r[k] = 1'bx; return r; end
    for (int k = 0; k < w; k++) r[k] = f[61 * s + off + k];
    return r;
  endfunction
  function automatic logic [63:0] nbits(logic [575:0] f, int a, int b, int c, int w);
    logic [63:0] r = '0;
    if (a > 5) begin for (int k = 0; k < w; k++) r[k] = 1'bx; return r; end
    for (int k = 0; k < w; k++) r[k] = (c + k < 24) ? f[96 * a + 24 * b + c + k] : 1'bx;
    return r;
  endfunction
  logic [31:0] x = 32'h1f2e3d4c;
  function automatic logic [31:0] nx(logic [31:0] q);
    q ^= q << 13; q ^= q >> 17; q ^= q << 5;
    return q;
  endfunction
  int bad = 0, nchk = 0, nskip = 0, nbrk = 0, noor = 0, npart = 0, ntop = 0, nstr = 0, ncnt = 0;
  typedef bit [31:0] u32;   // X read as 0, so the hash is the same in 2-state
  u32 h = 0;
  task automatic check();
    logic [487:0] fa = arr;
    logic [575:0] fn = nest;
    logic [31:0] ea = 32'h1;
    int ec = 0;
    logic [12:0] eh [8];
    logic [31:0] el [8];
    logic [15:0] ei [8];
    for (int i = 0; i < 8; i++) begin eh[i] = '0; el[i] = '0; ei[i] = '0; end
    for (int i = 0; i < 8; i++) begin
      if (skip[i]) begin nskip++; continue; end
      if (stop[i]) begin nbrk++; break; end
      eh[i] = 13'(fbits(fa, int'(sel[i]), 48, 13));
      if (perturb && i == 0) eh[i][12] = ~eh[i][12];
      el[i] = 32'(fbits(fa, int'(sel[i]), 16, 32));
      ei[i] = 16'(fbits(fa, int'(sel[i]), 0, 16));
      if (sel[i] < 0) noor++;
      if (sel[i] == 7) ntop++;
      if (sel[i] == 1 || sel[i] == 2 || sel[i] == 4 || sel[i] == 5) nstr++;   // fields across bit 64k
      if (mode[i]) ea = mix(ea, 32'(eh[i]));
      else begin ea = mix(ea, el[i]); ea = mix(ea, 32'(ei[i])); end
      ec++;
    end
    for (int i = 0; i < 8; i++) begin
      if (hiv[i] !== eh[i] || lov[i] !== el[i] || idv[i] !== ei[i]) begin
        bad++;
        if (bad < 5) $display("field %0d sel=%0d: got %h %h %h want %h %h %h", i, sel[i], hiv[i], lov[i], idv[i], eh[i], el[i], ei[i]);
      end
      h = {h[30:0], h[31]} ^ u32'({hiv[i], 3'(i), idv[i]}) ^ u32'(lov[i]);
    end
    if (acc !== ea || cnt != ec) begin
      bad++;
      if (bad < 5) $display("acc %h cnt %0d want %h %0d", acc, cnt, ea, ec);
    end
    ncnt += cnt;
    h ^= u32'(acc);
    for (int k = 0; k < 4; k++) begin
      logic [23:0] wv = 24'(nbits(fn, int'(na[k]), int'(nb[k]), 0, 24));
      logic [4:0] wb = 5'(nbits(fn, int'(na[k]), int'(nb[k]), int'(nc[k]), 5));
      if (nc[k] > 19) npart++;
      if (nv[k] !== wv || nbit[k] !== wb) begin
        bad++;
        if (bad < 5) $display("nest %0d [%0d][%0d][%0d+:5]: got %h %h want %h %h", k, na[k], nb[k], nc[k], nv[k], nbit[k], wv, wb);
      end
      h = {h[30:0], h[31]} ^ u32'({3'(k), nbit[k], nv[k]});
    end
    nchk++;
  endtask
  task automatic fill();
    for (int k = 0; k < 8; k++) begin
      x = nx(x); arr[k].lo = x;
      x = nx(x); arr[k].id = x[15:0]; arr[k].hi = x[28:16];
    end
    for (int a = 0; a < 6; a++) for (int b = 0; b < 4; b++) begin x = nx(x); nest[a][b] = x[23:0]; end
  endtask
  initial begin
    perturb = $test$plusargs("perturb");
    fill();
    // Directed: each bound, the word-straddling elements, negatives.
    skip = '0; stop = '0; mode = 8'b1010_1010;
    sel[0] = 0; sel[1] = 7; sel[2] = 1; sel[3] = -1; sel[4] = -8; sel[5] = 4; sel[6] = 2; sel[7] = 5;
    na[0] = 0; nb[0] = 0; nc[0] = 0;
    na[1] = 5; nb[1] = 3; nc[1] = 19;    // last element, exact fit at the top
    na[2] = 2; nb[2] = 1; nc[2] = 21;    // partly past the end
    na[3] = 6; nb[3] = 2; nc[3] = 31;    // out of range, wholly past
    #1 check();
    skip = 8'b0000_0100; stop = 8'b0010_0000; mode = 8'b0101_0101;
    #1 check();
    repeat (400) begin
      fill();
      x = nx(x); skip = x[7:0] & x[15:8]; stop = x[23:16] & x[31:24] & 8'hf0;
      x = nx(x); mode = x[7:0];
      for (int i = 0; i < 8; i++) begin x = nx(x); sel[i] = 4'(x[3:0]); end
      for (int k = 0; k < 4; k++) begin x = nx(x); na[k] = x[2:0]; nb[k] = x[4:3]; nc[k] = x[9:5]; end
      #1 check();
    end
    if (nskip == 0 || nbrk == 0 || noor == 0 || npart == 0 || ntop == 0 || nstr == 0)
      $fatal(1, "coverage: skip %0d break %0d oor %0d part %0d top %0d straddle %0d", nskip, nbrk, noor, npart, ntop, nstr);
    if (bad != 0) $fatal(1, "%0d mismatches", bad);
    $display("h=%08h checks=%0d passes=%0d oor=%0d part=%0d PASS", h, nchk, ncnt, noor, npart);
    $finish;
  end
endmodule
