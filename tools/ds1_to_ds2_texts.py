"""DS1 texts that converted records name by id, as level text tables (LH2) for DS2.

  python -I tools/ds1_to_ds2_texts.py TRANSLATED.json ... --ds1-text DIR --out DIR [--prefix ds1_texts]

DS1 and DS2 text fields store the same 32-bit text id (ObjectiveEntry header and body texts), so a DS1
objective shows its own text once a loaded LH2 carries the id. This collects every integer value of a
mapped *Text field, looks it up in the DS1 global text table per language (DS1 folder per DS2 language as
logs_suits/tools/ds1_logs.py), leaves out ids DS2's own global table already has, and writes
<prefix>.<lang>.lh2 (retail en header word, keys sorted) for the merge to add to the level root.
"""
import argparse
import json
import struct
from pathlib import Path

LANGS = {"en": "6B0631DC", "de": "12F4D5F8", "fr": "35594928", "es": "3B14B1B0"}
DS2_WORK = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work")


def lh2_read(path):
    d = Path(path).read_bytes()
    n = struct.unpack_from("<I", d, 0x10)[0]
    keys = struct.unpack_from("<%dI" % n, d, 0x20)
    offs = struct.unpack_from("<%dI" % n, d, 0x20 + 4 * n)
    return {k: d[o:d.index(b"\0", o)] for k, o in zip(keys, offs)}


def lh2_write(strings):
    keys = sorted(strings)
    offset = 0x20 + 8 * len(keys)
    body, offs = b"", []
    for k in keys:
        offs.append(offset + len(body))
        body += strings[k] + b"\0"
    return (struct.pack("<4sIIIIIII", b"LCH2", offset + len(body), 0x40000001, 0, len(keys), 1, 0, 0) +
            struct.pack("<%dI" % len(keys), *keys) + struct.pack("<%dI" % len(keys), *offs) + body)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("translated", nargs="+")
    ap.add_argument("--ds1-text", required=True, help="logs_suits/ds1_text (one folder per DS1 language)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--prefix", default="ds1_texts")
    a = ap.parse_args()
    ids = {}
    for p in a.translated:
        for e in json.loads(Path(p).read_text(encoding="utf-8"))["entities"]:
            for c in e["components"]:
                for f in c.get("fields", []):
                    if f["cmd"].endswith("Text") and f.get("ds2_type") in ("string", "int") and isinstance(f["value"], int):
                        ids.setdefault(f["value"] & 0xFFFFFFFF, "%s %s" % (e["ds1_class"], f["cmd"]))
    ds2 = {}
    for p in DS2_WORK.rglob("deadspace2_global.en.lh2"):
        ds2 = lh2_read(p)
        break
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    report = {}
    for lang, folder in LANGS.items():
        f = [p for p in (Path(a.ds1_text) / folder).rglob("*.LH2") if "deadspace_global" in p.name]
        if not f:
            raise SystemExit("no DS1 global text table for %s" % lang)
        tab = lh2_read(f[0])
        strings = {k: tab[k] for k in ids if k in tab and k not in ds2}
        (out / ("%s.%s.lh2" % (a.prefix, lang))).write_bytes(lh2_write(strings))
        report[lang] = {"texts": len(strings), "missing_in_ds1": sorted("%08X" % k for k in ids if k not in tab),
                        "already_in_ds2": sum(1 for k in ids if k in ds2)}
    (out / ("%s.json" % a.prefix)).write_bytes(json.dumps({"ids": {"%08X" % k: v for k, v in ids.items()},
                                                            "languages": report}, indent=1).encode("utf-8"))
    print("text ids %d: %s" % (len(ids), ", ".join("%s %d" % (l, r["texts"]) for l, r in report.items())))


if __name__ == "__main__":
    main()
