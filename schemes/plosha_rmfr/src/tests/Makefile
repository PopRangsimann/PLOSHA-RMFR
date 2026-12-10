CXX      = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Werror -pthread -I..
LIBS     = -lssl -lcrypto -lpthread

SRCDIR   = ..
CRYPTODIR = ../../../../src/crypto

# Sources shared by all tests (no main.cpp, no des_engine)
COMMON_SRCS = \
    $(SRCDIR)/crypto_wrapper.cpp \
    $(SRCDIR)/fog_node.cpp \
    $(SRCDIR)/aflto.cpp \
    $(SRCDIR)/rmfr.cpp \
    $(SRCDIR)/ewma_predictor.cpp \
    $(SRCDIR)/sensor.cpp \
    $(SRCDIR)/plosha.cpp \
    $(SRCDIR)/metrics.cpp \
    $(CRYPTODIR)/paillier.cpp \
    $(CRYPTODIR)/modified_ecdsa.cpp

TESTS = \
    test_aflto_threshold_direction \
    test_rmfr_mode_completeness \
    test_state_migration \
    test_paillier_recovery

.PHONY: all run clean

all: $(TESTS)

$(TESTS): %: %.cpp $(COMMON_SRCS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LIBS)

run: all
	@echo "========================================"
	@echo "  PLOSHA-RMFR Claim Verification Tests"
	@echo "========================================"
	@failed=0; \
	for t in $(TESTS); do \
	    echo "\n--- $$t ---"; \
	    ./$$t; \
	    if [ $$? -ne 0 ]; then failed=$$((failed+1)); fi; \
	done; \
	echo "\n========================================"; \
	if [ $$failed -eq 0 ]; then \
	    echo "  ALL TESTS PASSED"; \
	else \
	    echo "  $$failed TEST(S) FAILED"; \
	    exit 1; \
	fi

# T7: run BEFORE benchmark to verify manifest, devices, signing
check-gramine:
	bash test_gramine_manifest.sh

# T8: run to prove teeTransform executes inside a real SGX enclave
check-tee:
	bash test_tee_hardware.sh

# T1+T6: run AFTER benchmark completes to verify SGX provenance
check-sgx:
	bash test_sgx_provenance.sh

clean:
	rm -f $(TESTS)
