# xcov capability probes

These are reproducible capability probes for the `ucapi` / `urg` parity work.
They intentionally do not reuse historical `tmp/ucapi-probe` conclusions.

## Environment

- Repository root as working directory.
- `XVERIF_TEST_EXECUTION_ENV=host`
- VCS `X-2025.06-SP1`
- Fixture cache already prepared under `.xverif-test-cache/fixtures/`.
- C++ backend built with `make -C xcov`.

## ABI probe

```bash
make -C xcov
mkdir -p xcov/tests/capability_probes/build
g++ -std=c++17 -Ixcov/src \
  -o xcov/tests/capability_probes/build/probe_ucapi_abi \
  xcov/tests/capability_probes/probe_ucapi_abi.cpp \
  xcov/build/src/coverage/ucapi_loader.o \
  xcov/build/src/core/errors.o -ldl
```

Usage:

```bash
VDB=$(realpath .xverif-test-cache/fixtures/xcov.comprehensive/versions/*/resources/comprehensive.vdb)
./xcov/tests/capability_probes/build/probe_ucapi_abi alliter "$VDB" ${TMPDIR:-/tmp}/alliter
./xcov/tests/capability_probes/build/probe_ucapi_abi instance "$VDB" ${TMPDIR:-/tmp}/instance
./xcov/tests/capability_probes/build/probe_ucapi_abi functional "$VDB" ${TMPDIR:-/tmp}/functional
```

The probe prints status/get flag/EL paths and must be run twice; results are
recorded in `doc/agents/xcov-ucapi-probe-results.md`.

## Backend probe

```bash
.conda-xverif/bin/python xcov/tests/capability_probes/probe_backend.py \
  > xcov/tests/capability_probes/results/backend.json
.conda-xverif/bin/python xcov/tests/capability_probes/probe_policy.py
.conda-xverif/bin/python xcov/tests/capability_probes/probe_roundtrip.py
.conda-xverif/bin/python xcov/tests/capability_probes/probe_exports.py
```

It runs `tools/xcov --stdio-loop` once per backend and records response
codes, selected counts, artifact paths and elapsed times. `probe_policy.py`
checks export roots/`..`, `probe_roundtrip.py` checks CSV/EL cross-backend
loading, and `probe_exports.py` checks `exclude.add exports` and gap IDs.
Run each twice for reproducibility.

## Rules

- Every capability conclusion needs a positive example and a negative control.
- Do not use stale `tmp/` results as evidence.
- Do not move to production implementation until the matching matrix row is
  confirmed.
