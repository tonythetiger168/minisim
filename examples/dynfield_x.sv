// 4-state: run-time field selects with X/Z in the index or in the data.
// An unknown index reads all X; X/Z data bits come through bit for bit.
module dynfield_x;
  typedef struct packed { logic [12:0] hi; logic [31:0] lo; logic [15:0] id; } f_t;
  f_t [7:0] arr;
  logic [5:0][3:0][23:0] nest;
  logic signed [3:0] s;
  logic [2:0] a; logic [1:0] b; logic [4:0] c;
  logic [12:0] hi; logic [31:0] lo; logic [15:0] id; logic [4:0] nb;
  always_comb begin
    hi = '0; lo = '0; id = '0;
    for (int i = 0; i < 2; i++) begin
      if (i == 1) begin hi = arr[s].hi; lo = arr[s].lo; id = arr[s].id; end
    end
    nb = nest[a][b][c +: 5];
  end
  int bad = 0;
  task automatic want(string what, logic [63:0] got, logic [63:0] exp);
    if (got !== exp) begin bad++; $display("%s: got %h want %h", what, got, exp); end
  endtask
  initial begin
    foreach (arr[k]) arr[k] = {13'(k + 1), 32'(k * 32'h01010101), 16'(k * 16'h1111)};
    foreach (nest[i, j]) nest[i][j] = 24'(i * 4 + j) * 24'h010101;
    arr[1].hi = 13'b1_0000_0x00_z001;      // X/Z data across the word boundary
    arr[1].lo = 32'hx0z0_0001;
    nest[3][2] = 24'b0000_0000_0000_0000_zx10_1100;
    s = 1; a = 3; b = 2; c = 2;
    #1 want("data hi", hi, {51'b0, 13'b1_0000_0x00_z001});
    want("data lo", lo, {32'b0, 32'hx0z0_0001});
    want("data id", id, {48'b0, 16'h1111});
    want("nest data", nb, {59'b0, 5'bx1011});
    s = 4'bx001; a = 3'bz11; c = 0;
    #1 want("x index hi", hi, {51'b0, 13'bx});
    want("x index lo", lo, {32'b0, 32'bx});
    want("x index id", id, {48'b0, 16'bx});
    want("z index nest", nb, {59'b0, 5'bx});
    s = 7; a = 5; b = 3; c = 4'bx;
    #1 want("top hi", hi, {51'b0, 13'(8)});
    want("x part offset", nb, {59'b0, 5'bx});
    s = -3; a = 7; c = 22;
    #1 want("negative", lo, {32'b0, 32'bx});
    want("out of range", nb, {59'b0, 5'bx});
    a = 0; b = 1; c = 22;
    #1 want("partly past", nb, {59'b0, 3'bxxx, 2'(24'(1) * 24'h010101 >> 22)});
    if (bad != 0) $fatal(1, "%0d mismatches", bad);
    $display("dynfield_x PASS");
    $finish;
  end
endmodule
