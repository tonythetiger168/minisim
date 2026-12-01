// IEEE 1800-2023 33.3.1.1: when a design element is declared twice in one
// invocation, the last one encountered is used, with a warning; msim applies
// this to packages as to cells, as when each file is compiled into the work
// library in order (PULP's bender flows list a vendored register package,
// then a generated one with more fields). The package below is the first
// declaration; data/pkgdup/regs_pkg.sv declares it again and wins.
//! icarus-skip: Icarus 13 rejects a second declaration of a package
//! args: data/pkgdup/regs_pkg.sv
package regs_pkg;
  typedef struct packed { logic [7:0] ctrl; logic [7:0] cmp0; } regs_t;
  localparam int NumCmp = 1;
endpackage
module top;
  import regs_pkg::*;
  regs_t r;
  initial begin
    r = '0;
    r.cmp1 = 8'h5a;
    $display("NumCmp=%0d width=%0d cmp1=%h", NumCmp, $bits(regs_t), r.cmp1);
  end
endmodule
//> NumCmp=2 width=24 cmp1=5a
