// IEEE 1800-2023 7.5.1: new[n] with an n the machine cannot hold (here an
// unconstrained random size, about 512 GB) ends the run with an error at its
// line, not an internal crash (issue #679). Output before it is kept.
//! icarus-skip: the size is chosen to exceed any machine's memory
//! exit: 1
module t;
  bit [1023:0] q[];
  int unsigned n = 32'hFFFF_FFF0;
  initial begin
    $display("before");
    q = new[n];
    $display("not reached");
  end
endmodule
//> before
