// A clocked block's private working values written at run-time positions,
// checked every cycle against an independent model:
//   automatic logic [383:0] b = busy;   bit writes b[i], part-select b[ps +: 4],
//                                       overlapping and copying writes
//   automatic logic [7:0] a [4];        element bits a[i][j], a[i][p +: 2]
// Indices run past the end (384..511): those writes must be ignored, and a
// part-select partly past the end writes only its bits inside the vector.
// Two seeds; directed cases for bits 0, 31, 32, 383, 384 and 511; the
// number of wake-ups of an always @(busy) must equal the number of cycles in
// which the model changed. Any failure ends the run with $fatal, so it
// does not depend on comparing output with the interpreter.
module bidx_sb #(parameter logic [31:0] SEED = 32'h13579bdf, parameter int WAKES = 374);
  logic clk = 0, rst_n = 0;
  always #5 clk = ~clk;
  logic [383:0] busy;
  logic [31:0]  amix;
  logic [3:0]   v;
  logic [8:0]   tg [4];
  logic [1:0]   fire;
  logic [8:0]   pd [2];
  logic [8:0]   ps;
  logic [3:0]   pv;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) busy <= '0;
    else begin
      automatic logic [383:0] b = busy;
      for (int k = 0; k < 4; k++) if (v[k]) b[tg[k]] = 1'b0;
      for (int i = 0; i < 2; i++) if (fire[i]) b[pd[i]] = 1'b1;
      b[ps +: 4] = pv;
      b[tg[0]] = b[9'(pd[0] % 384)];
      busy <= b;
    end
  end
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) amix <= '0;
    else begin
      automatic logic [7:0] a [4] = '{default: 8'h00};
      for (int i = 0; i < 4; i++) a[tg[i][1:0]][pd[i % 2][2:0]] = v[i];
      a[pd[1][1:0]][ps[2:0] +: 2] ^= pv[1:0];
      amix <= {a[3], a[2], a[1], a[0]};
    end
  end

  // The model: plain bit loops on a function's own copy.
  function automatic logic [383:0] nbusy(logic [383:0] m);
    for (int k = 0; k < 4; k++) if (v[k] && tg[k] < 384) m[tg[k]] = 1'b0;
    for (int i = 0; i < 2; i++) if (fire[i] && pd[i] < 384) m[pd[i]] = 1'b1;
    for (int j = 0; j < 4; j++) if (int'(ps) + j < 384) m[int'(ps) + j] = pv[j];
    if (tg[0] < 384) m[tg[0]] = m[pd[0] % 384];
    return m;
  endfunction
  function automatic logic [31:0] namix();
    logic [31:0] r = 0;
    int e, s;
    for (int i = 0; i < 4; i++) r[tg[i][1:0] * 8 + pd[i % 2][2:0]] = v[i];
    e = pd[1][1:0];
    for (int j = 0; j < 2; j++) begin
      s = int'(ps[2:0]) + j;
      if (s < 8) r[e * 8 + s] = r[e * 8 + s] ^ pv[j];
    end
    return r;
  endfunction

  logic [31:0] x = SEED;
  function automatic logic [31:0] nx(logic [31:0] q);   // xorshift32
    q ^= q << 13; q ^= q >> 17; q ^= q << 5;
    return q;
  endfunction
  logic [383:0] m = '0;
  logic [31:0]  am = '0;
  int bad = 0, wakes = 0, chg = 0, cyc = 0;
  bit started = 0, done = 0;
  always @(busy) if (started) wakes++;

  task automatic step();   // the inputs are set: one clock, then check
    logic [383:0] nm = nbusy(m);
    if (nm !== m) chg++;
    m = nm; am = namix();
    @(negedge clk);
    cyc++;
    if (busy !== m || amix !== am) begin
      bad++;
      if (bad <= 3) $display("%m cycle %0d: busy/amix differ from the model", cyc);
    end
  endtask
  task automatic quiet();  // inputs that change nothing
    v = 0; fire = 0; ps = 9'd500; pv = 0;
    foreach (tg[i]) tg[i] = 9'd400;
    foreach (pd[i]) pd[i] = 9'd400;
  endtask
  task automatic show(string what, logic [5:0] want, int wones);
    logic [5:0] got = {busy[511 % 384], busy[383], busy[32], busy[31], busy[1], busy[0]};
    $display("%m %s: bits{127,383,32,31,1,0}=%b ones=%0d", what, got, $countones(busy));
    if (got !== want || $countones(busy) != wones) begin
      bad++;
      $display("%m %s: want %b ones=%0d", what, want, wones);
    end
  endtask

  initial begin
    v = 0; fire = 0; ps = 0; pv = 0;
    foreach (tg[i]) tg[i] = 0;
    foreach (pd[i]) pd[i] = 0;
    #12 rst_n = 1;
    @(negedge clk);
    started = 1;
    repeat (300) begin
      x = nx(x); v = x[3:0]; fire = x[5:4]; pv = x[9:6];
      x = nx(x); ps = x[8:0];
      foreach (tg[i]) begin x = nx(x); tg[i] = x[8:0]; end
      foreach (pd[i]) begin x = nx(x); pd[i] = x[8:0]; end
      step();
    end
    // Directed: clear everything, then known bits.
    quiet(); ps = 0; pv = 0;
    for (int w = 0; w < 96; w++) begin ps = 9'(w * 4); step(); end
    quiet(); step(); show("cleared", 6'b000000, 0);
    quiet(); fire = 2'b11; pd[0] = 0; pd[1] = 31; tg[0] = 0; step();
    show("set 0 and 31", 6'b000101, 2);
    quiet(); fire = 2'b11; pd[0] = 32; pd[1] = 383; tg[0] = 32; step();
    show("set 32 and 383", 6'b011101, 4);
    quiet(); fire = 2'b11; pd[0] = 384; pd[1] = 511; step();
    show("set 384 and 511 (ignored)", 6'b011101, 4);
    quiet(); v = 4'b1111; tg[0] = 384; tg[1] = 511; tg[2] = 31; tg[3] = 383; step();
    show("clear 384, 511, 31, 383", 6'b001001, 2);
    quiet(); ps = 381; pv = 4'b1111; step();
    show("b[381 +: 4] = 1111 (bit 384 ignored)", 6'b011001, 5);
    quiet(); ps = 0; pv = 4'b0110; step();
    show("b[0 +: 4] = 0110", 6'b011010, 6);
    quiet(); v = 4'b0001; tg[0] = 1; fire = 2'b01; pd[0] = 1; step();
    show("clear then set bit 1, copy b[1] = b[1]", 6'b011010, 6);
    quiet(); v = 4'b0001; tg[0] = 32; fire = 2'b00; pd[0] = 0; step();
    show("copy b[32] = b[0]", 6'b010010, 5);
    quiet(); fire = 2'b01; pd[0] = 0; tg[0] = 383; step();
    show("set 0, copy b[383] = b[0]", 6'b010011, 6);
    $display("%m seed %08h: cycles=%0d bad=%0d wakes=%0d changes=%0d", SEED, cyc, bad, wakes, chg);
    if (bad != 0) $fatal(1, "%m: %0d mismatches", bad);
    if (wakes != chg) $fatal(1, "%m: %0d wake-ups, the model changed %0d times", wakes, chg);
    if (cyc != 406) $fatal(1, "%m: %0d cycles, want 406", cyc);
    if (wakes != WAKES) $fatal(1, "%m: %0d wake-ups, want %0d", wakes, WAKES);
    done = 1;
  end
endmodule

module seqtmp_bidx2;
  bidx_sb #(32'h13579bdf, 374) s1();
  bidx_sb #(32'h2468ace1, 381) s2();
  initial begin
    #6000;
    if (!s1.done || !s2.done) $fatal(1, "a scoreboard did not finish");
    $display("PASS");
    $finish;
  end
endmodule
