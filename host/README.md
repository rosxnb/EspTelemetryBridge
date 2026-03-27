# tbhost

Host-side tools for EspTelemetryBridge. See the top-level README for usage.

```bash
python3 -m venv .venv && .venv/bin/pip install -e '.[dev]'
.venv/bin/tbhost decode 54420112010a08000000000036010000010300000c000000b793
.venv/bin/pytest -q
```
