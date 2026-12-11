CXX      = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Werror -pthread -I..
LIBS     = -lssl -lcrypto -lpthread

SRCDIR   = ..

# Sources shared by all tests (everything except main.cpp)
COMMON_SRCS = \
    $(SRCDIR)/crypto.cpp \
    $(SRCDIR)/phases.cpp \
    $(SRCDIR)/engine.cpp \
    $(SRCDIR)/experiments.cpp \
    $(SRCDIR)/metrics.cpp \
    $(SRCDIR)/provenance.cpp \
    $(SRCDIR)/sev_snp_attest.cpp

TESTS = \
    test_equations \
    test_crypto \
    test_engine \
    test_paper_trace

.PHONY: all run clean

all: $(TESTS)

$(TESTS): %: %.cpp $(COMMON_SRCS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LIBS)

run: all
	@failed=0; \
	for t in $(TESTS); do \
	    echo "--- $$t ---"; \
	    ./$$t || failed=$$((failed+1)); \
	done; \
	if [ $$failed -eq 0 ]; then echo "ALL TESTS PASSED"; else echo "$$failed TEST(S) FAILED"; exit 1; fi

# T7: Gramine manifest (SGX hosts only)
check-gramine:
	bash test_gramine_manifest.sh

# T8: TEE transform inside a Gramine-SGX enclave
check-tee:
	bash test_tee_hardware.sh

# T1+T6: provenance of benchmark output
check-sgx:
	bash test_sgx_provenance.sh

clean:
	rm -f $(TESTS)
