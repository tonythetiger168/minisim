// A memory read port wider than 64 bits (firtool's SRAM models: Rocket's
// cache tag and data arrays, its queue RAMs) is cut into private pieces in
// the cycle domain, each read from its slice of the array element in place
// (codegen.hpp fx, Slice of ArrRead). Covers an index past the end (48
// entries, 6-bit index), a descending range, the 'bx of a disabled read
// (0 with -x-assign 0) and partial element writes. Run with -x-assign 0
// -x-initial 0.
module widearr;
    reg clk = 0;
    reg [83:0] mem [0:47];
    reg [99:0] dmem [7:2];
    reg [5:0] raddr, waddr;
    reg [2:0] daddr;
    reg ren, rmode;
    reg [63:0] acc;
    wire [83:0] rdata = ren & ~rmode ? mem[raddr] : 84'bx;
    wire [99:0] ddata = dmem[daddr];
    always @(posedge clk) begin
        raddr <= raddr + 6'd5;
        waddr <= waddr + 6'd3;
        daddr <= daddr + 3'd1;
        ren <= ~ren | acc[3];
        rmode <= acc[7] & acc[2];
        if (acc[1]) mem[waddr][41:0] <= acc[41:0];
        if (acc[4]) mem[waddr][83:42] <= {acc[20:0], acc[63:43]};
        dmem[daddr] <= {ddata[35:0], ddata[99:36]} ^ {36'h0, acc};
        acc <= acc * 64'd6364136223846793005 + {44'h0, rdata[83:64]} + rdata[63:0] + ddata[99:36] + {rdata[70:7]};
    end
    integer i;
    initial begin
        raddr = 0; waddr = 0; daddr = 0; ren = 0; rmode = 0; acc = 1;
        for (i = 0; i < 48; i = i + 1) mem[i] = {i[19:0], 32'h9e3779b9 * i, 32'h7f4a7c15 ^ i};
        for (i = 2; i < 8; i = i + 1) dmem[i] = {36'h0, 64'h0123456789abcdef * i};
        repeat (3000) begin #1 clk = 1; #1 clk = 0; end
        $display("acc=%0d", acc);
        $finish;
    end
endmodule
