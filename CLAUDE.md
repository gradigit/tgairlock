# Working on tgairlock

- Build and test: `uv run --no-project --with ninja sh check.sh` (core) and `uv run --no-project --with ninja sh native/build.sh` (TDLib worker, offline tests). Both print a run folder under `build/runs` with the full log.
- Every change to what agents can reach or send goes through the policy (`src/policy.cpp`), the outbox fingerprint (`src/outbox.cpp`), the pre-send check (`native/preflight.hpp`) and an offline test. Keep agent-reachable TDLib calls to reads, `downloadFile` and `native/dispatch.hpp`.
- Owner commands are signed and may contain only lowercase letters, digits, spaces, `-` and `_` (`src/owner_key.hpp`).
- Never commit Telegram credentials, session folders, real chat IDs or message content. Tests use synthetic data.
