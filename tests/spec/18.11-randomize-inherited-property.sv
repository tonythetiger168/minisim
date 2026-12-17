// IEEE 1800-2023 18.11: the arguments of randomize(v, ...) may be any
// property of the object, an inherited one included (issue #679). Only the
// named variables change; the others keep their values.
//! icarus-skip: Icarus 13 does not support randomize()
class base;
  rand int unsigned d;
  rand int unsigned e;
  constraint cd { d inside {[10:20]}; }
endclass
class child extends base;
  rand bit [7:0] k;
  function bit f();
    e = 7;
    k = 5;
    if (!this.randomize(d)) return 0;
    if (!(d inside {[10:20]}) || e != 7 || k != 5) return 0;
    if (!randomize(d, k) with { k == 9; }) return 0;
    return d inside {[10:20]} && k == 9 && e == 7;
  endfunction
endclass
class grandchild extends child;
endclass
module t;
  initial begin
    static child c = new;
    static grandchild g = new;
    static grandchild h = new;
    $display("child %0d", c.f());
    $display("grandchild %0d", g.f());
    h.d = 15;   // not randomized: a state variable its constraint still holds
    $display("outside %0d", h.randomize(e) && h.d == 15 && h.k == 0);
  end
endmodule
//> child 1
//> grandchild 1
//> outside 1
