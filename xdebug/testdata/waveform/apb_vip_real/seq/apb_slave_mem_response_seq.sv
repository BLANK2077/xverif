// APB slave response model.
//
// The slave agent is active, so this sequence owns every completed access: it
// keeps a 32-bit memory with PSTRB byte-lane semantics, injects wait states
// derived from the address, and returns PSLVERR on the dedicated error window.
// Only public VIP API is used: the base sequence supplies cfg/p_sequencer and
// the response_request_port handshake.
class apb_slave_mem_response_seq extends svt_apb_slave_base_sequence;
  `uvm_object_utils(apb_slave_mem_response_seq)

  bit [31:0] memory[bit [31:0]];
  int unsigned response_count;

  function new(string name = "apb_slave_mem_response_seq");
    super.new(name);
    response_count = 0;
  endfunction

  virtual task body();
    svt_apb_slave_transaction req;
    bit [31:0] address;
    bit [31:0] current;

    super.body();
    sink_responses();

    forever begin
      p_sequencer.response_request_port.peek(req);
      req.cfg = cfg;

      if (!req.randomize()) begin
        `uvm_fatal("APB_SLAVE_SEQ", "Unable to randomize slave response")
      end

      address = req.address;
      // Deterministic wait profile: 0/1/2/3 cycles selected by address bits.
      req.num_wait_cycles = address[3:2];

      if (req.xact_type == svt_apb_transaction::WRITE) begin
        current = memory.exists(address) ? memory[address] : 32'h0;
        memory[address] = apply_strobe(current, req.data, req.pstrb);
        req.pslverr_enable = 0;
      end else begin
        if (address == 32'h0000_00F0) begin
          req.pslverr_enable = 1;
          req.data = 32'hBAD0_00F0;
        end else begin
          req.pslverr_enable = 0;
          req.data = memory.exists(address) ? memory[address] : 32'h0;
        end
      end

      `uvm_send(req)
      response_count++;
    end
  endtask

  function bit [31:0] apply_strobe(
      bit [31:0] original,
      bit [31:0] value,
      bit [3:0] strobe
  );
    bit [31:0] merged;
    merged = original;
    for (int lane = 0; lane < 4; lane++) begin
      if (strobe[lane]) merged[lane*8 +: 8] = value[lane*8 +: 8];
    end
    return merged;
  endfunction
endclass
