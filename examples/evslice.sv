// A hand-written sensitivity list that names vectors by their full range
// (`always @(a[2:0] or ...)`, as C910's generated RTL does) waits on the
// vectors themselves, so the block joins the static comb schedule like
// `always @*`.
module evslice_lch #(parameter WIDTH = 3) (
    input clk, input rst_b, input [2:0] a, input [2:0] b, input ea, input eb,
    output reg [WIDTH-1:0] x);
    reg [2:0] lch_rdy;
    always @(posedge clk or negedge rst_b)
        if (!rst_b) lch_rdy <= 0;
        else if (ea) lch_rdy[WIDTH-1:0] <= a[WIDTH-1:0];
        else lch_rdy[WIDTH-1:0] <= lch_rdy[WIDTH-1:0];
    always @( a[2:0]
           or lch_rdy[2:0]
           or b[2:0]
           or eb
           or ea)
    begin
        case ({eb, ea})
            2'b01:   x[WIDTH-1:0] = a[WIDTH-1:0];
            2'b10:   x[WIDTH-1:0] = b[WIDTH-1:0];
            default: x[WIDTH-1:0] = lch_rdy[WIDTH-1:0];
        endcase
    end
endmodule

module evslice;
    reg clk = 0, rst_b = 0;
    reg [31:0] s = 1, acc = 0;
    wire [2:0] x;
    evslice_lch u(clk, rst_b, s[2:0], s[5:3], s[6], s[7], x);
    initial begin
        repeat (3000) begin
            #5 clk = 1;
            #5 clk = 0;
            rst_b = 1;
            s = s ^ (s << 13); s = s ^ (s >> 17); s = s ^ (s << 5);
            #1 acc = acc * 31 + x;
        end
        $display("acc=%0d", acc);
        $finish;
    end
endmodule
