`timescale 1ns/1ns
// IEEE 1800-2023 32.4.1, 32.9: an SDF value whose entry for the selected
// delay mode is empty, such as (2::4) read as TYPICAL, is not annotated:
// the delay keeps its value. The annotator warns once, naming how many
// values were left out, so that delays silently left at their old value are
// not mistaken for annotated ones.
//! icarus-skip: Icarus 13 does not back-annotate specify paths
module bufp(input A, output Z);
  assign Z = A;
  specify
    (A => Z) = 1;
  endspecify
endmodule
module top;
  reg a = 0;
  wire z1, z2;
  bufp u1(a, z1);
  bufp u2(a, z2);
  initial begin
    $sdf_annotate("data/sdf/32.4.1-missing-mtm-entry.sdf", top, , "/dev/stdout");
    #10 a = 1;
    #10 a = 0;
    #10 $finish;
  end
  always @(z1) if ($time > 5) $display("%0t z1=%b", $time, z1);
  always @(z2) if ($time > 5) $display("%0t z2=%b", $time, z2);
endmodule

//> SDF data/sdf/32.4.1-missing-mtm-entry.sdf -> top (TYPICAL)
//> data/sdf/32.4.1-missing-mtm-entry.sdf:6: IOPATH A Z -> top.u1 (1 path)
//> data/sdf/32.4.1-missing-mtm-entry.sdf:9: IOPATH A Z -> top.u2 (1 path)
//> Warning: data/sdf/32.4.1-missing-mtm-entry.sdf:6: 1 value has no TYPICAL entry (as in (min::max)) and was not annotated; select another delay mode or give that entry
//> 2 annotations, 1 warnings
//> 11 z1=1
//> 15 z2=1
//> 21 z1=0
//> 25 z2=0
