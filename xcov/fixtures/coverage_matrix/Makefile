RUN_DIR ?= out
SOURCE := $(abspath design.sv)
CM := line+cond+branch+tgl+fsm+assert
VDB_ROOT := $(abspath $(RUN_DIR))
BUILD_FULL := $(VDB_ROOT)/build_full
BUILD_CODE := $(VDB_ROOT)/build_code
BUILD_FUNC := $(VDB_ROOT)/build_func
SIMV_FULL := $(BUILD_FULL)/simv
SIMV_CODE := $(BUILD_CODE)/simv
SIMV_FUNC := $(BUILD_FUNC)/simv
FULL_TPL := $(VDB_ROOT)/template_full.vdb
CODE_TPL := $(VDB_ROOT)/template_code.vdb
URG := $(VCS_HOME)/bin/urg

ifeq ($(strip $(VCS_HOME)),)
$(error VCS_HOME is required to build xcov.coverage_matrix)
endif

define run_full
	rm -rf "$(VDB_ROOT)/$(1).vdb"; cp -a "$(FULL_TPL)" "$(VDB_ROOT)/$(1).vdb"; \
	( cd "$(BUILD_FULL)" && "$(SIMV_FULL)" -cm $(CM) -cm_dir "$(VDB_ROOT)/$(1).vdb" -cm_name $(1) +CASE=$(2) )
endef

define run_code
	rm -rf "$(VDB_ROOT)/$(1).vdb"; cp -a "$(CODE_TPL)" "$(VDB_ROOT)/$(1).vdb"; \
	( cd "$(BUILD_CODE)" && "$(SIMV_CODE)" -cm $(CM) -cm_dir "$(VDB_ROOT)/$(1).vdb" -cm_name $(1) +CASE=$(2) )
endef

define run_func
	rm -rf "$(VDB_ROOT)/$(1).vdb"; \
	( cd "$(BUILD_FUNC)" && "$(SIMV_FUNC)" -cm_dir "$(VDB_ROOT)/$(1).vdb" -cm_name $(1) +CASE=$(2) )
endef

.PHONY: fixture
fixture:
	mkdir -p "$(RUN_DIR)" "$(BUILD_FULL)" "$(BUILD_CODE)" "$(BUILD_FUNC)"
	( cd "$(BUILD_FULL)" && vcs -full64 -sverilog -kdb -debug_access+all \
		-cm $(CM) -cm_dir "$(FULL_TPL)" -o simv "$(SOURCE)" )
	( cd "$(BUILD_CODE)" && vcs -full64 -sverilog -kdb -debug_access+all \
		-cm $(CM) +define+NO_FUNC -cm_dir "$(CODE_TPL)" -o simv "$(SOURCE)" )
	( cd "$(BUILD_FUNC)" && vcs -full64 -sverilog -kdb -debug_access+all \
		-cm_dir "$(VDB_ROOT)/template_func.vdb" -o simv "$(SOURCE)" )
	$(call run_full,full_case1,1)
	$(call run_full,full_case1_repeat,1)
	$(call run_full,full_case2,2)
	$(call run_code,code_case1,1)
	$(call run_code,code_case1_repeat,1)
	$(call run_code,code_case2,2)
	$(call run_func,func_case1,1)
	$(call run_func,func_case1_repeat,1)
	$(call run_func,func_case2,2)
	rm -rf "$(VDB_ROOT)/full_combined.vdb"; cp -a "$(FULL_TPL)" "$(VDB_ROOT)/full_combined.vdb"
	( cd "$(BUILD_FULL)" && "$(SIMV_FULL)" -cm $(CM) -cm_dir "$(VDB_ROOT)/full_combined.vdb" -cm_name case1 +CASE=1 )
	( cd "$(BUILD_FULL)" && "$(SIMV_FULL)" -cm $(CM) -cm_dir "$(VDB_ROOT)/full_combined.vdb" -cm_name case2 +CASE=2 )
	( cd "$(BUILD_FULL)" && "$(SIMV_FULL)" -cm $(CM) -cm_dir "$(VDB_ROOT)/full_combined.vdb" -cm_name case1_repeat +CASE=1 )
	rm -rf "$(VDB_ROOT)/code_combined.vdb"; cp -a "$(CODE_TPL)" "$(VDB_ROOT)/code_combined.vdb"
	( cd "$(BUILD_CODE)" && "$(SIMV_CODE)" -cm $(CM) -cm_dir "$(VDB_ROOT)/code_combined.vdb" -cm_name case1 +CASE=1 )
	( cd "$(BUILD_CODE)" && "$(SIMV_CODE)" -cm $(CM) -cm_dir "$(VDB_ROOT)/code_combined.vdb" -cm_name case2 +CASE=2 )
	rm -rf "$(VDB_ROOT)/func_combined.vdb"
	( cd "$(BUILD_FUNC)" && "$(SIMV_FUNC)" -cm_dir "$(VDB_ROOT)/func_combined.vdb" -cm_name case1 +CASE=1 )
	( cd "$(BUILD_FUNC)" && "$(SIMV_FUNC)" -cm_dir "$(VDB_ROOT)/func_combined.vdb" -cm_name case2 +CASE=2 )
	$(URG) -full64 -dir "$(VDB_ROOT)/full_case1.vdb" "$(VDB_ROOT)/full_case2.vdb" "$(VDB_ROOT)/full_case1_repeat.vdb" -dbname "$(VDB_ROOT)/full_merged.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/full_case1.vdb" "$(VDB_ROOT)/full_case1_repeat.vdb" -dbname "$(VDB_ROOT)/full_merged_same.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/code_case1.vdb" "$(VDB_ROOT)/code_case2.vdb" -dbname "$(VDB_ROOT)/code_merged.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/code_case1.vdb" "$(VDB_ROOT)/code_case1_repeat.vdb" -dbname "$(VDB_ROOT)/code_merged_same.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/func_case1.vdb" "$(VDB_ROOT)/func_case2.vdb" -dbname "$(VDB_ROOT)/func_merged.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/func_case1.vdb" "$(VDB_ROOT)/func_case1_repeat.vdb" -dbname "$(VDB_ROOT)/func_merged_same.vdb" -noreport
	$(URG) -full64 -dir "$(VDB_ROOT)/code_case1.vdb" "$(VDB_ROOT)/func_case2.vdb" -dbname "$(VDB_ROOT)/mixed_merged.vdb" -noreport

.PHONY: clean
clean:
	rm -rf "$(RUN_DIR)"
