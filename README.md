# PLOSHA-RMFR

**Predictive Adaptive Hierarchical Slot Aggregation with Risk-Aware Multi-Layer Fault Recovery**

A discrete-event simulation benchmark for privacy-preserving, fault-tolerant data aggregation at the IIoT fog layer.

---

## About

Industrial IoT deployments push sensor data through a fog layer before it reaches the cloud. That layer has to solve three problems at the same time, and they pull against each other:

- **Privacy** — fog nodes should aggregate readings without being trusted to see them.
- **Scheduling** — fog nodes are not identical, so work has to be placed according to what each node can actually handle.
- **Fault tolerance** — nodes fail mid-collection, and recovering should not mean re-collecting an entire epoch.

PLOSHA-RMFR is a framework that addresses all three together. **PLOSHA** splits an aggregation epoch into hierarchical micro-slots, sized adaptively from an EWMA prediction of incoming load, so a failure costs only the slot in flight rather than the whole epoch. **RMFR** handles recovery across multiple layers, weighted by the risk each failure actually poses. An **AFLTO** feedback loop tunes the system as it runs.

This repository is the experimental arm of that work: a C++ discrete-event simulator that runs the framework end to end and measures how it behaves under real execution, alongside independent reimplementations of four published schemes evaluated on the same input.

## What's in here

**The framework under test.** A unified simulation pipeline covering initialization, EWMA prediction, PLOSHA aggregation, RMFR recovery, and AFLTO feedback. Every experiment runs the same pipeline and varies one thing.

**Real cryptography, not stand-ins.** Aggregation runs over data encrypted with the **Paillier cryptosystem** (additively homomorphic, so fog nodes sum ciphertexts without decrypting), and messages are authenticated with a **modified ECDSA supporting batch verification**. These are linked against OpenSSL and GMP rather than simulated as fixed cost estimates, so their overhead shows up in the measurements.

**Execution inside a TEE.** The proposed scheme can run inside an Intel SGX enclave via Gramine, which lets unmodified C++ execute in an enclave without hand-written EDL files. A native execution path exists for hardware without SGX.

**Four baselines for comparison.** Each is an independent implementation of its source paper, never a fork of another scheme in this repo:

| Scheme | Reference | Focus |
|---|---|---|
| Robust IIoT | Shang et al., *IEEE TII* 2024 | Privacy-preserving encrypted aggregation |
| FedDQN | Choppara & Mangalampalli, *IEEE Access* 2025 | Learning-based adaptive scheduling |
| FT-Workflow | Ren & Yao, *IEEE TSC* 2026 | Hybrid fault-tolerant workflow scheduling |
| FT-Serverless | Xu et al., *IEEE TSC* 2026 | Fault-tolerant serverless edge stream processing |

**A shared dataset.** Every scheme reads the same input, derived from the Kaggle Smart Manufacturing dataset with Gaussian jitter applied to duplicated machines so fog nodes are genuinely heterogeneous. The transformer is seeded, so the input is reproducible.

## What the experiments investigate

Seven experiments, each varying a single independent variable:

1. Whether hierarchical slot aggregation earns its complexity over flat-epoch aggregation.
2. How well each scheduler distributes work across fog nodes of unequal capability.
3. How recovery behaves as the fog-node failure rate climbs.
4. How much data a mid-aggregation failure exposes, as a function of micro-slot granularity.
5. What recovery costs in communication overhead.
6. Whether the AFLTO feedback loop contributes anything measurable.
7. How the scheduling behaviour changes as the spread in node capability widens.

## Methodological stance

The performance figures in the original PLOSHA-RMFR paper are **theoretical projections**, not measurements from a running system. This benchmark exists to find out what the framework actually does when executed.

There is no attempt to steer the empirical results toward the paper's numbers. Results that contradict the theoretical baseline are treated as equally valid findings and reported as observed. Simulation output is never derived analytically from the paper's formulas, and never tuned to favour any scheme — including the proposed one.

## Repository layout

```
PLOSHA-RMFR/
├── dataset/          Shared input and its seeded generator
├── src/crypto/       Paillier and modified ECDSA implementations
├── schemes/          One folder per scheme: source plus per-experiment results
├── plots/            Central plotting script and generated comparison graphs
├── References/       Source paper and reference material
├── docs/             Implementation plans
└── archive/          Legacy Python prototype (superseded)
```

## Status

Experimental. This is research code supporting an academic paper, not a production system.

## License

No license has been applied yet; reuse rights are currently unspecified.
