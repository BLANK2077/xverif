TOP ?= ..

CXXSTD := -std=c++17
include $(TOP)/mk/common_flags.mk

TOOLCHAIN_ID ?=
OUT_DIR ?=
ifneq ($(strip $(TOOLCHAIN_ID)),)
BUILD ?= build/toolchains/$(TOOLCHAIN_ID)
else
BUILD ?= build
endif
ifneq ($(strip $(OUT_DIR)),)
EXE   ?= $(OUT_DIR)/xcov
else
EXE   ?= bin/xcov
endif

OPT ?= -O2
EXTRA_CXXFLAGS ?=
EXTRA_LDFLAGS  ?=
CONDA_PYTHON = $(abspath $(TOP)/.conda-xverif/bin/python)
PYTHON ?= $(if $(wildcard $(CONDA_PYTHON)),$(CONDA_PYTHON),python3)

# Code coverage instrumentation is opt-in; ordinary builds must not change.
COVERAGE ?= 0
ifeq ($(COVERAGE),1)
COVERAGE_CXXFLAGS = --coverage -O0 -g
else
COVERAGE_CXXFLAGS =
endif

CXXFLAGS = $(COMMON_CXXFLAGS) $(OPT) -g -pthread \
           -I$(BUILD) -Isrc \
           -isystem $(TOP)/xdebug/third_party \
           $(COVERAGE_CXXFLAGS) $(EXTRA_CXXFLAGS)

LDFLAGS = -pthread -ldl -lcrypto -lstdc++fs $(EXTRA_LDFLAGS)

CORE_SRCS = \
	src/core/errors.cpp \
	src/core/fs.cpp \
	src/core/logging.cpp \
	src/core/sha256.cpp \
	src/core/run_manifest.cpp

API_SRCS = \
	src/api/schema.cpp \
	src/api/protocol.cpp

COVERAGE_SRCS = \
	src/coverage/ucapi_loader.cpp \
	src/coverage/ucapi_backend.cpp \
	src/coverage/coverage_ref.cpp

EXCLUSION_SRCS = \
	src/exclusion/el_parser.cpp \
	src/exclusion/csv_parser.cpp

SESSION_SRCS = \
	src/session/session.cpp

ACTION_SRCS = \
	src/actions/catalog.cpp \
	src/actions/dispatch.cpp

MAIN_SRCS = src/main.cpp

SRCS = $(CORE_SRCS) $(API_SRCS) $(COVERAGE_SRCS) $(EXCLUSION_SRCS) \
       $(SESSION_SRCS) $(ACTION_SRCS) $(MAIN_SRCS)

OBJS = $(SRCS:%.cpp=$(BUILD)/%.o)
DEPS = $(OBJS:.o=.d)

.DEFAULT_GOAL := all

all: $(EXE)

$(EXE): $(OBJS)
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILD)/%.o: %.cpp
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c -o $@ $<

-include $(DEPS)

ucapi-abi-check:
	$(PYTHON) tools/check_ucapi_abi.py --cxx="$(CXX)" --vcs-home="$(VCS_HOME)" $(if $(strip $(EXTRA_CXXFLAGS)),--cxxflags="$(EXTRA_CXXFLAGS)",)

clean:
	rm -rf $(BUILD) $(if $(strip $(OUT_DIR)),$(EXE),bin)

.PHONY: all clean ucapi-abi-check
