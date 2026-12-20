"""Check the compiled native host without connecting to a running OBS."""
import json
import os
from pathlib import Path
import subprocess
import sys

store = "chrome-extension://bhkgliokolhokadpjdcmjedgnlpgpnke/"
registration = Path(__file__).resolve().parents[1] / "packaging/app.neori.audio.json"
assert json.loads(registration.read_bytes())["allowed_origins"] == [store]

# On Linux a missing USER prevents connectPipe() from opening any socket.
env = os.environ.copy()
env.pop("USER", None)
for origin in (None, "", "chrome-extension://jjilknhjgpjioknhhmklbodobfnffbce/",
               store[:-1], store + "extra", store.replace("chrome-extension:", "https:"), store):
    result = subprocess.run([sys.argv[1]] + ([] if origin is None else [origin]), env=env,
                            capture_output=True, stdin=subprocess.DEVNULL, timeout=3)
    if origin == store:
        assert result.returncode == 2 and json.loads(result.stdout[4:]) == {"error": "obs-unavailable"}
    else:
        assert result.returncode == 1 and not result.stdout, origin
