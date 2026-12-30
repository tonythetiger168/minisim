// Clear-text testbench around the protected zq_leak_ip: its processes are
// the ones msim -compile may compile.
module leak_tb;
    reg clk = 0;
    reg [7:0] a = 0;
    wire [31:0] y;
    reg [31:0] sum = 0;
    zq_leak_ip u_ip (.clk(clk), .a(a), .y(y));
    always #5 clk = ~clk;
    always @(negedge clk) begin
        a <= a + 8'd3;
        sum <= sum + y;
    end
    initial begin
        #400 $display("leak_tb: sum=%08h y=%08h", sum, y);
        $finish;
    end
endmodule
