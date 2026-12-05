// AHB slave response model.
//
// The slave agent is active, so this sequence owns every completed transfer:
// it answers from the VIP built-in memory, inserts a deterministic wait profile
// and returns ERROR on the dedicated error window.
class ahb_slave_mem_response_seq extends svt_ahb_slave_transaction_base_sequence;
  `uvm_object_utils(ahb_slave_mem_response_seq)

  int unsigned response_count;

  function new(string name = "ahb_slave_mem_response_seq");
    super.new(name);
    response_count = 0;
  endfunction

  virtual task body();
    svt_ahb_slave_transaction req;

    super.body();
    sink_responses();

    forever begin
      p_sequencer.response_request_port.peek(req);
      req.cfg = cfg;

      if (!req.randomize()) begin
        `uvm_fatal("AHB_SLAVE_SEQ", "Unable to randomize slave response")
      end

      req.num_wait_cycles = req.addr[3:2] % 4;
      req.response_type = (req.addr == 32'h0000_00F0)
          ? svt_ahb_transaction::ERROR
          : svt_ahb_transaction::OKAY;

      if (req.xact_type == svt_ahb_transaction::WRITE) begin
        put_write_transaction_data_to_mem(req);
      end else begin
        get_read_data_from_mem_to_transaction(req);
      end

      `uvm_send(req)
      response_count++;
    end
  endtask
endclass
