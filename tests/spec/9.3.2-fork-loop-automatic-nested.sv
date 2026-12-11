// IEEE 1800-2023 9.3.2, 6.21: each pass of a loop body makes new automatic
// variables, and a fork ... join_none started in that pass sees that pass's
// variable, also when the fork is nested under an if or a begin-end, in a
// class task and in a module's initial block.
//! icarus-skip: Icarus 13 has no classes
module top;
  string proto[4] = '{"chi", "axi4", "chi", "axi4"};
  task automatic w(string tag, int mi); #1 $display("%s mi=%0d", tag, mi); endtask
  class C;
    task run(int ms[$]);
      for (int i = 0; i < ms.size(); i++) begin
        automatic int mi = ms[i];
        if (proto[mi] != "chi") fork w("cls-if", mi); join_none
      end
      wait fork;
      for (int i = 0; i < ms.size(); i++) begin
        automatic int mi = ms[i];
        if (proto[mi] == "chi") begin fork w("cls-begin", mi); join_none end
      end
      wait fork;
    endtask
  endclass
  initial begin
    static C c = new;
    static int ms[$] = '{0, 1, 2, 3};
    for (int i = 0; i < 4; i++) begin
      automatic int mi = ms[i];
      fork w("mod", mi); join_none
    end
    wait fork;
    for (int i = 0; i < 4; i++) begin
      automatic int mi = ms[i];
      if (mi & 1) fork w("mod-if", mi); join_none
    end
    wait fork;
    c.run('{0, 1, 2, 3});
    $finish;
  end
endmodule
//> mod mi=0
//> mod mi=1
//> mod mi=2
//> mod mi=3
//> mod-if mi=1
//> mod-if mi=3
//> cls-if mi=1
//> cls-if mi=3
//> cls-begin mi=0
//> cls-begin mi=2
