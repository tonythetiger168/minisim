// 2-state operators on values wider than 64 bits, the fields taken out of
// them up to 64 bits wide: the -compile fast path computes them in words
// (WV<N>, codegen fxW) instead of Val. As Chisel writes an FPU datapath:
// a 108-bit sum of extended mantissas, a mux of two wide vectors, a
// compare of 70-bit tags, a parity over a cache line.
module wideops;
  reg clk = 0;
  reg [63:0] a, b, c;
  reg [31:0] acc;
  reg [9:0] n = 0;
  reg [7:0] s;
  always #5 clk = ~clk;
  wire [127:0] x = {a, b}, y = {b ^ c, a + c};
  wire [107:0] sum = {a[43:0], b} + {c, a[43:0]}, dif = {a[43:0], b} - {c, a[43:0]};
  wire [127:0] an = x & y, orr = x | ~y, xo = x ^ y;
  wire [127:0] mx = s[0] ? x : y;
  wire [127:0] sl = x << s, sr = y >> s;
  wire signed [129:0] sx = $signed({c[1:0], x});
  wire signed [129:0] sa = sx >>> s;
  wire signed [129:0] ss = sx + $signed({2'b11, y});
  wire [69:0] t1 = {a[5:0], b}, t2 = {c[5:0], b};
  wire eq = t1 == t2, ne = x != y, lt = x < y, ge = sx >= $signed({2'b10, y});
  wire ro = |(x & y & {64'h0, 64'h1}), ra = &{x, 64'hffffffffffffffff}, rx = ^{x, y};
  wire la = (x & y) && (x | y), ln = !(x & 128'h0);
  wire [191:0] big = {sum[107:44], an[127:64], {48'h0, s, s}} ^ {mx[63:0], orr[63:0], xo[127:64]};
  wire [127:0] pm = {a, b} * {c, a};
  wire [255:0] xx = {x, y};
  wire [7:0] ds = xx[s[6:0] +: 8];
  wire [95:0] dw = xx[s[6:0] +: 96];
  wire [4098:0] mon = {4095'h0, s[3:0]} << {4089'h0, s[1:0], b[7:0]};
  wire [4098:0] clr = 4099'hf << c[5:0];
  wire [63:0] f11 = pm[100:37], f12 = dw[95:32], f13 = mon[300:237] ^ mon[63:0] ^ mon[4098:4035] ^ clr[63:0];
  wire [63:0] f1 = sum[107:44], f2 = dif[63:0], f3 = an[95:32], f4 = mx[127:64], f5 = sl[100:37], f6 = sr[63:0];
  wire [63:0] f7 = sa[129:66], f8 = ss[63:0], f9 = big[191:128], f10 = big[127:64];
  wire [31:0] mix = f1[31:0] ^ f2[63:32] ^ f3[31:0] ^ f4[63:32] ^ f5[31:0] ^ f6[63:32] ^ f7[31:0] ^ f8[63:32] ^ f9[31:0] ^ f10[63:32] ^ f11[31:0] ^ f12[63:32] ^ f13[31:0] ^ f13[63:32] ^ {ds, 24'h0};
  initial begin a = 64'h0123456789abcdef; b = 64'hfedcba9876543210; c = 64'h5555aaaa3333cccc; s = 0; acc = 0; end
  always @(posedge clk) begin
    acc <= (acc * 33) ^ mix ^ {eq, ne, lt, ge, ro, ra, rx, la, ln, 23'h0};
    a <= {a[62:0], a[63] ^ a[60]} + 64'h9e3779b97f4a7c15;
    b <= b + {a[31:0], 32'h1};
    c <= c ^ (b >> 3);
    if (n % 7 == 0) b[5:0] <= c[5:0] ^ a[5:0];
    s <= s + 13;
    n <= n + 1;
    if (n == 400) begin $display("acc=%h", acc); $finish; end
  end
endmodule
