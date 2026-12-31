# Optional untracked site/local toolchain overrides (gitignored).
# Set LOCAL_MK= (empty) to disable loading mk/local.mk (e.g. isolated toolchain builds).
LOCAL_MK ?= $(TOP)/mk/local.mk

ifeq ($(origin CXX),default)
undefine CXX
endif

ifneq ($(strip $(LOCAL_MK)),)
-include $(LOCAL_MK)
endif

CXX ?= g++
CXXSTD ?= -std=c++11
WARN_FLAGS ?= -Wall

COMMON_CXXFLAGS ?= $(WARN_FLAGS) $(CXXSTD)
