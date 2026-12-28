// rnm_adc: an ideal N-bit analog-to-digital converter on a real input
// (docs/RNM.md). On each rising edge of clk it samples vin and, after
// TCONV seconds, gives the code of the step it falls in:
// code = floor((vin - VREFN) / LSB), LSB = (VREFP - VREFN) / 2**BITS,
// clamped to 0 .. 2**BITS - 1 (TWOS: the same code with its top bit
// flipped, two's complement about mid-scale). A high-impedance input
// (RNM_Z) gives x.
module rnm_adc import rnm_pkg::*; #(parameter int BITS = 8, parameter real VREFP = 1.0, parameter real VREFN = 0.0,
                 parameter bit TWOS = 0, parameter real TCONV = 0.0)
  (input rnm_real vin, input logic clk, output logic [BITS-1:0] code);
  timeunit 1ns; timeprecision 1fs;
  localparam real LSB = (VREFP - VREFN) / (2.0 ** BITS);
  initial code = 'x;
  always @(posedge clk) begin
    automatic real v = vin;
    automatic logic [BITS-1:0] c;
    if (is_z(v)) c = 'x;
    else begin
      automatic real s = $floor((v - VREFN) / LSB);
      if (s < 0) s = 0;
      if (s > 2.0 ** BITS - 1) s = 2.0 ** BITS - 1;
      c = BITS'(longint'(s));
      if (TWOS) c[BITS-1] = ~c[BITS-1];
    end
    if (TCONV > 0) code <= #(TCONV * 1e9) c;
    else code <= c;
  end
endmodule
