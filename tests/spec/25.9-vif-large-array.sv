// IEEE 1800-2023 25.9, 7.4: an unpacked array member of any size can be read
// and written through a virtual interface, element by element with constant
// or run-time indices, in one and several dimensions. An index outside the
// array reads the element default (x for 4-state, 0 for 2-state) and a write
// there changes nothing.
//! icarus-skip: Icarus 13 has no virtual interfaces
interface big_if;
  logic [31:0] img [16][64][4];   // 4096 elements
  bit   [15:0] mem [6000];        // over 4096 elements, 2-state
  logic [7:0]  lut [300];
endinterface
class chk;
  virtual big_if v;
  function new(virtual big_if v); this.v = v; endfunction
  function int unsigned sum_img();
    int unsigned s = 0;
    for (int a = 0; a < 16; a++)
      for (int b = 0; b < 64; b++)
        for (int c = 0; c < 4; c++) s += v.img[a][b][c];
    return s;
  endfunction
endclass
module top;
  big_if u();
  virtual big_if v;
  chk c;
  int k, off, line;
  initial begin
    v = u;
    c = new(v);
    for (int a = 0; a < 16; a++)
      for (int b = 0; b < 64; b++)
        for (int d = 0; d < 4; d++) u.img[a][b][d] = a * 1000 + b * 10 + d;
    for (int i = 0; i < 6000; i++) v.mem[i] = i * 3;
    foreach (v.lut[i]) v.lut[i] = i;
    $display("img %0d %0d %0d", v.img[0][0][0], v.img[15][63][3], v.img[7][33][2]);
    off = 'h1234 + 4 * 5; line = off >> 4;
    $display("idx %0d", v.img[line % 16][line / 16][(off >> 2) % 4]);
    k = 5999; $display("mem %0d %0d %0d", v.mem[0], v.mem[k], v.mem[4097]);
    $display("lut %0d %0d", v.lut[299], u.lut[256]);
    k = 6000; $display("oob %0d %h %h", v.mem[k], v.lut[k], v.img[k - 5984][0][0]);
    v.mem[k] = 7; v.mem[k - 1] = 16'hbeef;
    $display("wr %h %h", u.mem[5999], v.mem[5998]);
    $display("sum %0d", c.sum_img());
    $finish;
  end
endmodule
//> img 0 15633 7332
//> idx 4182
//> mem 0 17997 12291
//> lut 43 0
//> oob 0 xx xxxxxxxx
//> wr beef 464a
//> sum 32016384
