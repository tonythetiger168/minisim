// Edges of signals the compiled pass writes as a default and then their
// value: posedge / negedge waiters, a clocked process, a process waiting in
// mid-body and level readers, several of each, must see the same edges in
// the same order as the interpreter (counts and order printed, not only a
// checksum).
module pe_gen(input logic [3:0] a, output logic pulse, output logic step, output logic [3:0] lvl);
  always_comb begin
    pulse = 1'b0;
    if (a[0] && !a[2]) pulse = 1'b1;
    step = a[1] ^ a[3];
    lvl = '0;
    lvl = a + 4'd1;
  end
endmodule
module pass_edges;
  logic clk = 0;
  always #5 clk = ~clk;
  logic [3:0] a = 4'h3;
  logic pulse, step;
  logic [3:0] lvl;
  pe_gen u(.a(a), .pulse(pulse), .step(step), .lvl(lvl));
  int np = 0, nn = 0, ns = 0, nl = 0, nm = 0, nf = 0;
  int ord[$];
  always @(posedge pulse) if ($time > 0) begin np++; ord.push_back(1); end   // time 0: initial x edges, ordered differently by design
  always @(negedge pulse) if ($time > 0) begin nn++; ord.push_back(2); end
  always @(step) if ($time > 0) begin ns++; ord.push_back(3); end
  logic [3:0] seen;
  always @* seen = lvl;
  always_ff @(posedge pulse) if ($time > 0) nf++;          // clocked on the pulse
  int np2 = 0;
  always @(posedge pulse or posedge step) if ($time > 0) np2++;   // a second edge reader
  initial forever begin @(pulse); if ($time > 0) nm++; end // waiting in mid-body
  always @(posedge clk) a <= a * 4'd5 + 4'd3;
  initial begin
    repeat (40) @(posedge clk);
    #1;
    $display("np=%0d nn=%0d ns=%0d nf=%0d nm=%0d np2=%0d seen=%h", np, nn, ns, nf, nm, np2, seen);
    $write("ord=");
    foreach (ord[i]) if (i < 40) $write("%0d", ord[i]);
    $display("");
    $finish;
  end
endmodule
