// (v >> i)[k:0] of a vector wider than 64 bits, i known only at run time:
// the -compile fast path takes the field from 64-bit words (wext) instead
// of shifting a wide value. As firtool writes a cache's valid bit table:
// _T = {vb_255, ..., vb_0} >> {idx, 2'h0}; v = _T[3:0]. Fields that cross a word, a shift
// past the end (0), a wide constant and a wide register as the vector.
// Also (v << i)[k:j] and ($signed(v) >>> i)[k] (firtool's write masks:
// 15'hF << n and $signed(65'h1_0000_0000_0000_0000) >>> n), and a shift
// amount as wide as the vector ({250'h1, x}: huge, and the plain value),
// and a vector with a wide constant inside ({1023'h0, x} << n).
module widesel;
  reg clk = 0;
  reg [63:0] a, b, c, d;
  reg [7:0] i;
  reg [199:0] wr;
  reg [31:0] acc;
  wire [255:0] cat = {d, c, b, a};
  wire [255:0] s1 = cat >> i, s4 = cat >> {i, 2'h0};
  wire [199:0] sk = 200'hdeadbeef_01234567_89abcdef_fedcba98_76543210_55aa55aa_0f >> i, sw = wr >> i;
  wire       bit1 = s1[0];
  wire [5:0] f6   = s4[5:0];
  wire [9:0] fx   = s1[9:0];
  wire [7:0] kc   = sk[7:0];
  wire [3:0] rw   = sw[3:0];
  wire [255:0] mk = 256'hf << {248'h0, i}, mh = 256'hf << {248'h1, i};
  wire signed [64:0] am = $signed(65'h10000000000000000) >>> {57'h0, i};
  wire signed [129:0] an = $signed({2'b10, cat[127:0]}) >>> {122'h0, i};
  wire [7:0] m1 = mk[71:64], m2 = mh[7:0];
  wire       a1 = am[40], a2 = an[129 - 3];
  wire [5:0] a3 = an[127:122];
  wire [1087:0] wz = {1023'h0, i[0], b} << {1080'h0, i}, wq = {200'h1, wr, a} >> {1080'h0, i};
  wire [7:0] z1 = wz[135:128], z2 = wq[7:0];
  reg [9:0] n = 0;
  always #5 clk = ~clk;
  initial begin
    a = 64'h0123456789abcdef; b = 64'hfedcba9876543210; c = 64'h5555aaaa3333cccc; d = 64'hf0f0f0f00f0f0f0f;
    wr = {8'hc3, 192'h1111222233334444_5555666677778888_99990000aaaabbbb}; i = 0; acc = 0;
  end
  always @(posedge clk) begin
    acc <= acc * 33 + {bit1, f6, fx, kc, rw} ^ {m1, m2, a1, a2, a3, z1 ^ z2, 8'h0};
    i <= i + 7;
    a <= {a[62:0], a[63] ^ a[60]};
    n <= n + 1;
    if (n == 300) begin $display("acc=%h", acc); $finish; end
  end
endmodule
