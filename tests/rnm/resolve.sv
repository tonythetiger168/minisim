// rnm_pkg nettypes: how each combines its drivers, drivers that switch off
// (RNM_Z), and a net with no driver on.
//! args: ../../rnm/rnm_pkg.sv -top tb
//> sum 3.75 avg 1.875 max 2.25 min 1.50 one 0.70
//> off: sum 1.50 avg 1.500 max 1.50 min 1.50 one z
//> none: z z
//> errors=0
module tb;
  import rnm_pkg::*;
  rnm_sum s; rnm_avg a; rnm_max mx; rnm_min mn; rnm_real one, none1; rnm_sum none2;
  real d1 = 1.5, d2 = 2.25, o = 0.7;
  assign s = d1;  assign s = d2;
  assign a = d1;  assign a = d2;
  assign mx = d1; assign mx = d2;
  assign mn = d1; assign mn = d2;
  assign one = o;
  assign none1 = RNM_Z;
  int errors = 0;
  initial begin
    #1 $display("sum %0.2f avg %0.3f max %0.2f min %0.2f one %0.2f", s, a, mx, mn, one);
    d2 = RNM_Z; o = RNM_Z;
    #1 $display("off: sum %0.2f avg %0.3f max %0.2f min %0.2f one %s", s, a, mx, mn, is_z(one) ? "z" : "?");
    $display("none: %s %s", is_z(none1) ? "z" : "?", is_z(none2) ? "z" : "?");
    $display("errors=%0d", errors);
  end
endmodule
