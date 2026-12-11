// Coverage matrix fixture.
//
// One small design builds three coverage families:
//   * full   : code metrics + covergroup + assertion
//   * code   : code metrics only (compile with +define+NO_FUNC)
//   * func   : covergroup only (compile and run without -cm)
//
// `+CASE=1` and `+CASE=2` drive disjoint opcodes so that a merged database
// must be a strict superset of every single-case database. The coverpoints
// are gated by rst_n so reset/idle cycles cannot silently fill a bin.

module alu (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [1:0] op,
  input  logic [3:0] a,
  input  logic [3:0] b,
  output logic [3:0] result
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      result <= 4'h0;
    end else begin
      case (op)
        2'd0: result <= a + b;
        2'd1: result <= a - b;
        2'd2: result <= a & b;
        2'd3: result <= a | b;
      endcase
    end
  end

  property p_result_known;
    @(posedge clk) disable iff (!rst_n) !$isunknown(result);
  endproperty
  a_result_known: assert property (p_result_known);
endmodule

module top;
  logic       clk = 0;
  logic       rst_n = 0;
  logic [1:0] op = 2'd0;
  logic [3:0] a = 4'h0;
  logic [3:0] b = 4'h0;
  logic [3:0] result;

  alu u_alu (.clk, .rst_n, .op, .a, .b, .result);

`ifndef NO_FUNC
  covergroup op_cg @(posedge clk);
    option.per_instance = 1;
    cp_op: coverpoint op iff (rst_n) {
      bins add    = {2'd0};
      bins sub    = {2'd1};
      bins and_op = {2'd2};
      bins or_op  = {2'd3};
    }
    cp_hi: coverpoint a[3] iff (rst_n) {
      bins lo = {1'b0};
      bins hi = {1'b1};
    }
    x_op_hi: cross cp_op, cp_hi;
  endgroup
  op_cg cg = new;
`endif

  always #5 clk = ~clk;

  // Drive on the falling edge so the covergroup always samples a stable
  // value at the following rising edge.
  task automatic drive(input logic [1:0] value,
                       input logic [3:0] lhs,
                       input logic [3:0] rhs);
    @(negedge clk);
    op = value;
    a  = lhs;
    b  = rhs;
  endtask

  int case_id;
  initial begin
    if (!$value$plusargs("CASE=%0d", case_id)) case_id = 1;
    repeat (2) @(posedge clk);
    rst_n = 1;
    case (case_id)
      1: begin
        drive(2'd0, 4'h1, 4'h2);  // add, low
        drive(2'd1, 4'h3, 4'h1);  // sub, low
      end
      2: begin
        drive(2'd2, 4'h8, 4'h7);  // and, high
        drive(2'd3, 4'h9, 4'h6);  // or, high
      end
    endcase
    repeat (2) @(posedge clk);
    $finish;
  end
endmodule

`default_nettype wire
