// IEEE 1800-2023 6.24.1 Cast operator: a cast to a signed type gives a signed
// value even when its operand is an unsigned operation of the same width
// (11.8.1). int'(u % 31) - k is a signed difference, so a divide, an
// arithmetic shift, a modulus or a compare above it works on a signed
// operand. The reverse, unsigned'(s * 2), stays unsigned under a divide.
module top;
  int unsigned u = 3;
  int k = 15, n = 64, s = -4;
  int r;
  int unsigned ur;
  initial begin
    r = (int'(u % 31) - k) / 4;         $display("div %0d", r);
    r = (n * (int'(u % 31) - k)) / 100; $display("mul_div %0d", r);
    r = (int'(u + 0) - k) >>> 1;        $display("asr %0d", r);
    r = (n * (int'(u % 31) - k)) % 1000; $display("mod %0d", r);
    $display("lt %0d", (int'(u % 31) - k) < 0);
    r = n + (n * (int'(u % (2 * k + 1)) - k)) / 100; $display("jitter %0d", r);
    ur = unsigned'(s * 2) / 4;          $display("unsigned %0d", ur);
  end
endmodule
//> div -3
//> mul_div -7
//> asr -6
//> mod -768
//> lt 1
//> jitter 57
//> unsigned 1073741822
