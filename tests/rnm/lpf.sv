// rnm_lpf: a 1 V step through tau = 1 ns, stepped every 10 ps: after one
// and three time constants 1 - e^-1 and 1 - e^-3, exactly (the discrete
// response is exact at the steps).
//! args: -y ../../rnm +libext+.sv -top tb
//> 0.632121 0.950213
module tb;
  timeunit 1ns; timeprecision 1fs;
  real x = 0.0, y;
  rnm_lpf #(.TAU(1e-9), .TSTEP(1e-11)) f (.x, .y);
  initial begin
    #0.005 x = 1.0;
    #1.0 $write("%0.6f", y);
    #2.0 $display(" %0.6f", y);
    $finish;
  end
endmodule
