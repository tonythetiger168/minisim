// Protected IP for the -compile leak check in tests/protect_interop.sh: every
// name, constant, memory value and string here is distinctive, so the test
// can look for them in what msim -compile writes to disk.
module zq_leak_ip (
    input  wire        clk,
    input  wire [7:0]  a,
    output wire [31:0] y
);
    reg [31:0] zq_secret_acc = 32'hC0FFEE42;
    reg [31:0] zq_secret_mem [0:3];
    initial begin
        zq_secret_mem[0] = 32'hDEADB0B1;
        zq_secret_mem[1] = 32'h0BADF00D;
        zq_secret_mem[2] = 32'h5EC2E7A1;
        zq_secret_mem[3] = 32'h7A11F0E5;
    end
    always @(posedge clk) begin
        zq_secret_acc <= (zq_secret_acc * 32'h6D3A91C5) ^ zq_secret_mem[a[1:0]] ^ {24'h0, a};
        if (zq_secret_acc == 32'h13579BDF) $display("ZQ_SECRET_STRING_7731");
    end
    assign y = zq_secret_acc;
endmodule
