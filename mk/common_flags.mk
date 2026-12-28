CXX ?= g++
CXXSTD ?= -std=c++11
WARN_FLAGS ?= -Wall

COMMON_CXXFLAGS ?= $(WARN_FLAGS) $(CXXSTD)

# Optional untracked site/local toolchain overrides (gitignored).
-include $(TOP)/mk/local.mk
