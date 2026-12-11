`timescale 1ns/1ps

// Pin-level pass-through between the active SVT master and slave agents.
// Request signals flow master -> slave, response signals flow slave -> master.
module ahb_dut_wrapper (
  input logic clk,
  input logic rst_n,
  svt_ahb_if ahb_if
);
  assign ahb_if.slave_if[0].haddr     = ahb_if.master_if[0].haddr;
  assign ahb_if.slave_if[0].htrans    = ahb_if.master_if[0].htrans;
  assign ahb_if.slave_if[0].hwrite    = ahb_if.master_if[0].hwrite;
  assign ahb_if.slave_if[0].hsize     = ahb_if.master_if[0].hsize;
  assign ahb_if.slave_if[0].hburst    = ahb_if.master_if[0].hburst;
  assign ahb_if.slave_if[0].hprot     = ahb_if.master_if[0].hprot;
  assign ahb_if.slave_if[0].hnonsec   = ahb_if.master_if[0].hnonsec;
  // HMASTER/HMASTLOCK are interconnect-level signals, not master outputs.
  assign ahb_if.slave_if[0].hmaster   = '0;
  assign ahb_if.slave_if[0].hmastlock = 1'b0;
  assign ahb_if.slave_if[0].hwdata    = ahb_if.master_if[0].hwdata;
  assign ahb_if.slave_if[0].hsel      = 1'b1;

  assign ahb_if.master_if[0].hready = ahb_if.slave_if[0].hready;
  assign ahb_if.master_if[0].hresp  = ahb_if.slave_if[0].hresp;
  assign ahb_if.master_if[0].hrdata = ahb_if.slave_if[0].hrdata;
  assign ahb_if.master_if[0].hgrant = 1'b1;

  assign ahb_if.slave_if[0].hready_in = ahb_if.slave_if[0].hready;
endmodule
