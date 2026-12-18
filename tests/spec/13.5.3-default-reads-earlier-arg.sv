// IEEE 1800-2023 13.5.3: a default argument may name an earlier argument of
// the same call; it reads the value passed for it, also when the default
// calls a function, reads a member through a class handle, or the call is
// to an automatic task with a fork (the shape OpenTitan's csr_utils uses,
// issue #679).
//! icarus-skip: Icarus 13 has no classes
package p;
  class item;
    int v;
    function new(int v); this.v = v; endfunction
  endclass
  function automatic item get(int c); item i = new(c * 10); return i; endfunction
  function automatic int f(int i); return i * 10; endfunction
  function int fs(int i); return i * 100; endfunction
  task automatic a1(input int c, input int ex = f(c)); $display("a1 %0d", ex); endtask
  task automatic a2(input int c, input int ex = fs(c) + 1); $display("a2 %0d", ex); endtask
  task automatic a3(input item c, input item d = c); $display("a3 %0d", d.v); endtask
  task automatic a4(input item csr, input item ex = get(csr.v));
    fork #1 $display("a4 %0d %0d", csr.v, ex.v); join
  endtask
endpackage
module t;
  import p::*;
  class seq;
    item cs[$];
    task body();
      foreach (cs[i]) a4(.csr(cs[i]));
    endtask
  endclass
  initial begin
    static item c = new(7);
    static seq s = new;
    a1(3);
    a2(4);
    a3(c);
    s.cs.push_back(get(1));
    s.cs.push_back(get(2));
    s.body();
  end
endmodule
//> a1 30
//> a2 401
//> a3 7
//> a4 10 100
//> a4 20 200
