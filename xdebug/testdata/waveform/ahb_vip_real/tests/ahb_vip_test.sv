class ahb_vip_test extends uvm_test;
  `uvm_component_utils(ahb_vip_test)

  ahb_tb_env env;

  function new(string name = "ahb_vip_test", uvm_component parent = null);
    super.new(name, parent);
  endfunction

  function void build_phase(uvm_phase phase);
    svt_ahb_system_configuration cfg;

    super.build_phase(phase);
    cfg = new("cfg");
    cfg.num_masters = 1;
    cfg.num_slaves = 1;
    cfg.create_sub_cfgs(1, 1);
    cfg.ahb_lite = 1;
    cfg.master_cfg[0].is_active = 1;
    cfg.slave_cfg[0].is_active = 1;
    cfg.master_cfg[0].secure_enable = 1;
    cfg.slave_cfg[0].secure_enable = 1;
    cfg.set_addr_range(0, 32'h0000_0000, 32'hFFFF_FFFF);
    cfg.error_response_policy = svt_ahb_system_configuration::CONTINUE_ON_ERROR;
    uvm_config_db#(svt_ahb_system_configuration)::set(
        this,
        "env.ahb_system_env",
        "cfg",
        cfg
    );
    env = ahb_tb_env::type_id::create("env", this);
  endfunction

  task run_phase(uvm_phase phase);
    ahb_vip_sequence seq;
    ahb_slave_mem_response_seq slave_seq;

    phase.raise_objection(this);
    slave_seq = ahb_slave_mem_response_seq::type_id::create("slave_seq");
    fork
      slave_seq.start(env.ahb_system_env.slave[0].sequencer);
    join_none

    seq = ahb_vip_sequence::type_id::create("seq");
    seq.start(env.ahb_system_env.master[0].sequencer);
    #50ns;
    phase.drop_objection(this);
  endtask
endclass
