class apb_vip_test extends uvm_test;
  `uvm_component_utils(apb_vip_test)

  apb_vip_env env;

  function new(string name = "apb_vip_test", uvm_component parent = null);
    super.new(name, parent);
  endfunction

  function void build_phase(uvm_phase phase);
    svt_apb_system_configuration cfg;

    super.build_phase(phase);
    cfg = new("cfg");
    cfg.num_slaves = 1;
    cfg.create_sub_cfgs(1);
    cfg.pdata_width = svt_apb_system_configuration::PDATA_WIDTH_32;
    cfg.paddr_width = svt_apb_system_configuration::PADDR_WIDTH_32;
    cfg.is_active = 1;
    cfg.apb4_enable = 1;
    cfg.slave_cfg[0].is_active = 1;
    uvm_config_db#(svt_apb_system_configuration)::set(
        this,
        "env.apb_system_env",
        "cfg",
        cfg
    );
    env = apb_vip_env::type_id::create("env", this);
  endfunction

  task run_phase(uvm_phase phase);
    apb_vip_sequence seq;
    apb_slave_mem_response_seq slave_seq;

    phase.raise_objection(this);

    // The slave agent is active. Its response sequence runs for the whole test
    // and owns memory, wait states and PSLVERR injection.
    slave_seq = apb_slave_mem_response_seq::type_id::create("slave_seq");
    fork
      slave_seq.start(env.apb_system_env.slave[0].sequencer);
    join_none

    seq = apb_vip_sequence::type_id::create("seq");
    seq.start(env.apb_system_env.master.sequencer);
    #50ns;
    phase.drop_objection(this);
  endtask
endclass
