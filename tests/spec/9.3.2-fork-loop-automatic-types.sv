// IEEE 1800-2023 9.3.2 Parallel blocks / 6.21 Scope and lifetime: each pass of a loop body makes new automatic variables, so a fork join_none started in a pass sees that pass's value, for a class handle, a string, a real and an unpacked struct as well as an int.
//! icarus-skip: Icarus 13 has no classes
module top;
  typedef struct { int a; int b; } S;
  class Job; int m; function new(int m_); m = m_; endfunction endclass
  class T;
    task automatic wi(int m); #1 $display("m=%0d", m); endtask
    task automatic ws(string s); #1 $display("s=%s", s); endtask
    task automatic wr(real r); #1 $display("r=%0.1f", r); endtask
    task automatic wt(S x); #1 $display("st=%0d", x.a); endtask
    task run(Job jobs[$]);
      foreach (jobs[i]) begin automatic Job jj = jobs[i]; fork wi(jj.m); join_none end
      wait fork;
      for (int i = 0; i < jobs.size(); i++) begin automatic Job jj = jobs[i]; fork begin #1 $display("h=%0d", jj.m); end join_none end
      wait fork;
      foreach (jobs[i]) begin automatic string s = $sformatf("s%0d", i); fork ws(s); join_none end
      wait fork;
      foreach (jobs[i]) begin automatic real r = i + 0.5; fork wr(r); join_none end
      wait fork;
      foreach (jobs[i]) begin automatic S x; x.a = i; fork wt(x); join_none end
      wait fork;
    endtask
  endclass
  initial begin
    static T t = new; Job q[$];
    for (int i = 0; i < 3; i++) begin static Job x; x = new(10 + i); q.push_back(x); end
    t.run(q);
  end
endmodule
//> m=10
//> m=11
//> m=12
//> h=10
//> h=11
//> h=12
//> s=s0
//> s=s1
//> s=s2
//> r=0.5
//> r=1.5
//> r=2.5
//> st=0
//> st=1
//> st=2
