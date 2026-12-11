module dead_leaf (
  input  logic       clk,
  output logic [1:0] out
);
  always_ff @(posedge clk) out <= 2'd1;
endmodule

module mixed_leaf (
  input  logic       clk,
  input  logic       sel,
  output logic [1:0] out
);
  always_ff @(posedge clk) begin
    if (sel) out <= 2'd1;
    else     out <= 2'd2;
  end
endmodule

module top;
  logic clk = 0;
  logic dead_clk = 0;
  logic mixed_sel = 0;
  logic [1:0] dead_out, mixed_out;

  dead_leaf  u_dead  (.clk(dead_clk), .out(dead_out));
  mixed_leaf u_mixed (.clk(clk), .sel(mixed_sel), .out(mixed_out));

  always #5 clk = ~clk;

  initial begin
    mixed_sel = 1;
    #20 $finish;
  end
endmodule
