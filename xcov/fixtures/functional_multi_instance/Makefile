RUN_DIR ?= out
COVERAGE := line+cond+branch+tgl+fsm+assert
VDB := $(abspath $(RUN_DIR)/functional_multi_instance.vdb)
SIMV := $(abspath $(RUN_DIR)/simv)

.PHONY: fixture
fixture:
	mkdir -p "$(RUN_DIR)"
	cd "$(RUN_DIR)" && \
		vcs -full64 -sverilog -kdb -debug_access+all \
			-cm $(COVERAGE) -cm_dir "$(VDB)" -o "$(SIMV)" "$(abspath design.sv)"
	cd "$(RUN_DIR)" && \
		"$(SIMV)" -cm $(COVERAGE) -cm_dir "$(VDB)" -cm_name synth

.PHONY: clean
clean:
	rm -rf "$(RUN_DIR)"
