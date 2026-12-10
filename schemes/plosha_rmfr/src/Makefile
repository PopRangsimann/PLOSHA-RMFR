CXX = g++
# Embed the commit that produced the binary, for run_metadata.txt provenance.
# "-dirty" marks uncommitted changes; "unknown" means built outside git.
GIT_COMMIT := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)$(shell git diff --quiet HEAD -- . 2>/dev/null || echo -dirty)
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Werror -pthread -DGIT_COMMIT='"$(GIT_COMMIT)"'
LIBS = -lssl -lcrypto -lpthread

SRCS = main.cpp \
       crypto.cpp \
       phases.cpp \
       engine.cpp \
       experiments.cpp \
       metrics.cpp \
       provenance.cpp \
       sev_snp_attest.cpp

OBJS = $(SRCS:.cpp=.o)
TARGET = plosha_rmfr

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LIBS)

clean:
	rm -f $(TARGET) *.o
