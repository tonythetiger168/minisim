// rnm_lpf: a first-order low-pass of time constant TAU on a real signal
// (docs/RNM.md), stepped every TSTEP seconds with the exact discrete
// response y += (x - y) (1 - exp(-TSTEP / TAU)). For a DAC's reconstruction
// filter or a supply's settling.
module rnm_lpf #(parameter real TAU = 1e-9, parameter real TSTEP = 1e-10)
  (input real x, output real y);
  timeunit 1ns; timeprecision 1fs;
  localparam real A = 1.0 - $exp(-TSTEP / TAU);
  initial begin
    y = x;
    forever begin
      #(TSTEP * 1e9);
      y = y + (x - y) * A;
    end
  end
endmodule
