// IEEE 1800-2023 8.7: an object nothing refers to any more is reclaimed
// (msim -gc), and an object that is still referenced, from anywhere, keeps
// its values. Garbage is made in bulk so the collector runs many times while
// live objects are held only by a queue, an associative array key, an
// unpacked struct member at an odd bit offset, a mailbox, a running method's
// `this` and a process waiting on its event; a killed process that waits
// forever is woken later and just ends.
//! args: -gc
//! icarus-skip: Icarus 13 has no classes
module top;
  class C;
    int v; int d[];
    event e;
    function new(int v); this.v = v; d = new[8]; foreach (d[i]) d[i] = v + i; endfunction
    task slow(output int r); #50; r = v + d[7]; endtask   // only `this` refers to it while it waits
  endclass
  typedef struct { byte a; C h; bit [2:0] b; } S;
  C q[$];
  int byKey[C];
  S s;
  mailbox #(C) mb = new;
  C nbaObj;   // the waited-on object, until its event fires
  int got_slow, got_wait;
  event kick;
  process pk;
  task automatic churn(int n);   // garbage, across many time slots
    C t;
    for (int i = 0; i < n; i++) begin t = new(-1); if (i % 1000 == 0) #1; end
  endtask
  initial begin
    C k, m;
    for (int i = 0; i < 3; i++) begin k = new(10 * i); q.push_back(k); end
    k = new(77); byKey[k] = 5; k = null;
    s.a = 8'h5a; s.h = new(33); s.b = 3'b101;
    m = new(44); mb.put(m); m = null;
    fork begin C w; w = new(55); w.slow(got_slow); end join_none
    fork begin C x; x = new(66); nbaObj = x; fork automatic C y = x; begin @(y.e); got_wait = y.v; end join_none
                 #1 x = null; #59; ->nbaObj.e; nbaObj = null; end join_none
    // a killed process that waits for an event: its frame goes, and the event later only ends it
    fork begin C z; pk = process::self(); z = new(9); @kick; $display("never %0d", z.v); end join_none
    #1 pk.kill();
    churn(60000);
    ->kick;
    churn(30000);
    #100;
    churn(30000);
    foreach (q[i]) $display("q%0d %0d %0d", i, q[i].v, q[i].d[7]);
    foreach (byKey[c]) $display("key %0d %0d", c.v, byKey[c]);
    $display("s %h %0d %b", s.a, s.h.v, s.b);
    begin C r; mb.get(r); $display("mb %0d %0d", r.v, r.d[3]); end
    $display("slow %0d wait %0d killed %s", got_slow, got_wait, pk.status().name());
    $finish;
  end
endmodule
//> q0 0 7
//> q1 10 17
//> q2 20 27
//> key 77 5
//> s 5a 33 101
//> mb 44 47
//> slow 117 wait 66 killed KILLED
