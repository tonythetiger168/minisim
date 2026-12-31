// IEEE 1800-2023 11.5.1: an indexed part-select whose index is wider than 64
// bits reads x when the index is outside the vector, even when its low 64
// bits would name bits inside it; an index that fits reads as usual, and an
// x bit anywhere in it reads x.
//! icarus-skip: Icarus selects by the low bits of an index wider than 64 bits
module t;
  logic [99:0] big = 100'h1_0000_0000_0000_0000_0003;
  logic signed [99:0] neg = -100'sh1_0000_0000_0000_0000_0000;
  logic [99:0] four = 100'd4;
  logic signed [99:0] m2 = -100'sd2;
  logic [99:0] xhi = {1'bx, 99'd4};
  logic [15:0] v = 16'hbeef;
  initial begin
    $display("%b %b %b", v[big +: 4], v[big -: 4], v[neg +: 4]);
    $display("%b %b %b", v[four +: 4], v[m2 +: 4], v[xhi +: 4]);
  end
endmodule
//> xxxx xxxx xxxx
//> 1110 11xx xxxx
