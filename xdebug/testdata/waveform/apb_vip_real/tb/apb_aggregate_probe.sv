`timescale 1ns/1ps

// Aggregate-shape probe.
//
// xdebug guarantees that aggregate roots (arrays/structs) are rejected with
// SIGNAL_NOT_LEAF instead of being silently treated as scalars. This module
// keeps that contract anchored on the APB fixture now that the fixture no
// longer instantiates a device model. The counters toggle so the signals are
// always present in the dumped waveform.
module apb_aggregate_probe (
  input logic clk,
  input logic rst_n
);
  logic [31:0] registers [0:3];
  logic pready;

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      pready <= 1'b0;
      for (int i = 0; i < 4; i++) registers[i] <= '0;
    end else begin
      pready <= ~pready;
      for (int i = 0; i < 4; i++) registers[i] <= registers[i] + 1;
    end
  end
endmodule
