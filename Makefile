# GNU Make predefines CXX=g++ for C++ rules, so a plain `CXX ?=` would never
# take effect. Only auto-detect when the value is Make's built-in default;
# an explicit `make CXX=...` or an exported CXX always wins.
ifeq ($(origin CXX), default)
CXX := $(shell for c in clang++ g++ c++; do \
          command -v $$c >/dev/null 2>&1 && { echo $$c; break; }; \
        done)
endif
ifeq ($(strip $(CXX)),)
CXX := c++
endif

# The directory of THIS Makefile, not the directory make was invoked from.
# $(CURDIR) is the invocation directory, so `make -f /path/to/novis/Makefile`
# from elsewhere would bake the wrong source path into the binary.
NOVIS_ROOT := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

# NOVIS_SRC_DIR is baked into the binary so the native/LLVM/Wasm backends
# can find the runtime headers (nv_runtime.h, evaluator.h) no matter which
# directory the compiler is invoked from. Without it, "novis build" only
# worked from the repository root because the backends passed a literal
# "-Isrc".
CXXFLAGS = -std=c++17 -Wall -Wextra -O2 -Isrc \
           -DNOVIS_SRC_DIR='"$(NOVIS_ROOT)/src"'

# All non-main modules are header-only — only main.cpp is compiled. This is
# the whole point of the header-only layout: zero link-time work, and edits
# inside a .h trigger a single recompilation of main.cpp.
#
# zynta_runtime.cpp is the one exception: it provides C-linkage shims
# (extern "C" functions) the evaluator calls into. The .h is still
# header-only for the high-level helpers, but the shims must be
# compiled because `inline` + `extern "C"` doesn't emit a strong symbol.
SRC = src/main.cpp
ifeq ($(wildcard ../zynta/include/zynta_http.h),)
ZYNTA_SRC =
else
ZYNTA_SRC = src/zynta_runtime.cpp \
            ../zynta/src/zynta_json.cpp \
            ../zynta/src/zynta_db.cpp
CXXFLAGS += -I../zynta/include -DNOVIS_HAS_ZYNTA
# SQLite is the default fallback (no extra flags if pkg-config finds it).
# Both cflags and libs are needed: a non-system SQLite install (e.g. a
# homebrew/deps prefix) keeps sqlite3.h outside the default include path,
# so linking alone is not enough to compile zynta_db.cpp.
SQLITE_CFLAGS := $(shell pkg-config --cflags sqlite3 2>/dev/null)
SQLITE_LIBS := $(shell pkg-config --libs sqlite3 2>/dev/null || echo "-lsqlite3")
CXXFLAGS += $(SQLITE_CFLAGS)
ZYNTA_LIBS := $(SQLITE_LIBS)
# Postgres and MySQL are added when their headers are present.
ifeq ($(wildcard /opt/homebrew/opt/libpq/include/libpq-fe.h),)
else
ZYNTA_LIBS += -L/opt/homebrew/opt/libpq/lib -lpq
CXXFLAGS += -I/opt/homebrew/opt/libpq/include -DZYNTA_HAS_POSTGRES
endif
ifeq ($(shell which mysql_config 2>/dev/null),)
else
ZYNTA_LIBS += $(shell mysql_config --libs)
CXXFLAGS += $(shell mysql_config --cflags) -DZYNTA_HAS_MYSQL
endif
endif
OBJ = $(SRC:.cpp=.o) $(ZYNTA_SRC:.cpp=.o)
HDR = $(wildcard src/*.h)
# The zynta headers are header-only and are compiled into the novis
# binary, so a change to one of them has to trigger a rebuild here too.
# Without this, an edit to ../zynta/include/zynta_http.h was silently
# ignored and the binary kept the old behaviour: the cross-repo tests
# then ran against a stale server and could pass (or fail) for the
# wrong reason.
ZYNTA_HDR = $(wildcard ../zynta/include/*.h)
TARGET = novis

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(ZYNTA_LIBS)

$(OBJ): $(HDR) $(ZYNTA_HDR)

clean:
	rm -f $(OBJ) $(TARGET)

test: $(TARGET)
	bash tests/run_tests.sh

# Prints the runtime-header directory that gets baked into the binary. It is
# derived from the location of THIS Makefile, so it stays correct no matter
# which directory make was invoked from.
print-novis-src-dir:
	@echo $(NOVIS_ROOT)/src

.PHONY: all clean test print-novis-src-dir
