"""Compile the production objective dedupe core without native catch-up adapters."""
import sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
text = (root / "src/runtime_coop_objonce.inc").read_text(encoding="utf-8")
marker = "// A history entry on a joiner:"
if text.count(marker) != 1:
    raise SystemExit("objective core boundary changed")
output = Path(sys.argv[1])
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(text.split(marker)[0] + "\n}\n", encoding="utf-8")
