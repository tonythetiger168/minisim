// IEEE 1800-2023 21.4 and 23.6: the memory of $readmemh / $writememh can be
// named by a hierarchical name, as a testbench does to load a program into
// a RAM deep in the design (tb.dut.mem.ram). Run from tests/spec.
module ram;
  logic [15:0] m [0:3];
endmodule
module sub;
  ram r();
endmodule
module top;
  sub u();
  logic [15:0] src [0:3];
  initial begin
    foreach (src[i]) src[i] = 16'(16'hab00 + i);
    $writememh("spec_21_4_h.hex", src);
    $readmemh("spec_21_4_h.hex", u.r.m);
    $display("%h %h %h %h", u.r.m[0], u.r.m[1], u.r.m[2], u.r.m[3]);
    u.r.m[2] = 16'h1234;
    $writememh("spec_21_4_h.hex", u.r.m, 1, 2);
    $readmemh("spec_21_4_h.hex", src);
    $display("%h %h", src[0], src[1]);
  end
endmodule
//> ab00 ab01 ab02 ab03
//> ab01 1234
