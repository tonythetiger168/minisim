// rnm_dac: an ideal N-bit digital-to-analog converter onto a real net
// (docs/RNM.md). vout = VREFN + code * LSB, LSB = (VREFP - VREFN) / 2**BITS
// (TWOS: code is two's complement about mid-scale). A code with x or z
// bits drives RNM_Z (off). TSETTLE > 0: the output moves to each
// new value in a ramp of that many seconds, in STEPS steps.
module rnm_dac import rnm_pkg::*; #(parameter int BITS = 8, parameter real VREFP = 1.0, parameter real VREFN = 0.0,
                 parameter bit TWOS = 0, parameter real TSETTLE = 0.0, parameter int STEPS = 8)
  (input logic [BITS-1:0] code, output rnm_real vout);
  timeunit 1ns; timeprecision 1fs;
  localparam real LSB = (VREFP - VREFN) / (2.0 ** BITS);
  real v = RNM_Z;
  assign vout = v;
  function automatic real level(logic [BITS-1:0] c);
    if ($isunknown(c)) return RNM_Z;
    if (TWOS) c[BITS-1] = ~c[BITS-1];
    return VREFN + real'(c) * LSB;
  endfunction
  // Once at time 0, then at each change of code (a change during a ramp
  // takes effect when the ramp ends).
  initial forever begin
    automatic real to = level(code);
    if (TSETTLE <= 0 || is_z(to) || is_z(v)) v = to;
    else begin
      automatic real from = v;
      for (int k = 1; k <= STEPS; k++) begin
        #(TSETTLE * 1e9 / STEPS);
        v = from + (to - from) * k / STEPS;
      end
    end
    if (level(code) == to || (is_z(to) && is_z(level(code)))) @(code);
  end
endmodule
