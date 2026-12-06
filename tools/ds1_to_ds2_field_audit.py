"""Check translated DS1 fields against how retail DS2 records use the same field.

  python -I tools/ds1_to_ds2_field_audit.py TRANSLATED.json ... --retail RETAIL_VALUES.json [--json OUT]
          [--classes Switch,Mover] [--show]

RETAIL_VALUES.json comes from entities/tools/collect_retail_values.py (every retail stream: per class and
field id the flags, numeric range, sample texts and what GUID values point at). For every mapped DS1 value
the field's retail profile of the same class (else of any class) decides:
  ok          value kind and range fit retail use (a text seen in retail counts double)
  suspicious  wrong kind (text into a number, asset into an entity link, ...) or far outside the retail range
  unproven    the field never carries a value in retail, or nothing can be said
A shifted table shows up as many suspicious values in one class.
"""
import argparse
import collections
import json
import re
from pathlib import Path

TEXT = {10, 16, 17}
NUM = {0, 1, 2, 5, 7}


def asset_like(v):
    w = v.split("-")
    return len(w) == 4 and len(set(w[:3])) == 1


def judge(f, prof):
    """('ok'|'suspicious'|'unproven', reason)."""
    v = f["value"]
    if prof is None or not prof["n"]:
        return "unproven", "field unused in retail"
    flags = max(prof["flags"].items(), key=lambda kv: kv[1])[0]
    flags = int(flags)
    if isinstance(v, str) and re.fullmatch(r"[0-9A-F]{8}(-[0-9A-F]{8}){3}", v):
        if flags != 12:
            return "suspicious", "GUID into flags %d" % flags
        kinds = prof.get("guid") or {}
        rec, ass = kinds.get("record", 0), kinds.get("asset", 0)
        if asset_like(v) and rec > 3 * max(ass, 1) and not kinds.get("other"):
            return "suspicious", "asset id into an entity link"
        if not asset_like(v) and ass > 3 * max(rec + kinds.get("other", 0), 1):
            return "suspicious", "entity link into an asset field"
        return "ok", "guid"
    if isinstance(v, str):
        if flags in TEXT:
            return "ok", "text seen in retail" if v in prof.get("texts", ()) else "text"
        if flags in (1, 5):
            return "ok", "enum name"
        return "suspicious", "text into flags %d" % flags
    if isinstance(v, list):
        return ("ok", "vector") if flags in (13, 14, 15, 8, 3) else ("suspicious", "vector into flags %d" % flags)
    if isinstance(v, (int, float)):
        if flags == 10 and isinstance(v, int) and prof.get("num"):
            return "ok", "hashed name or text id"
        if flags in TEXT or flags == 12:
            return "suspicious", "number into flags %d" % flags
        num = prof.get("num")
        if flags == 7 and v not in (0, 1):
            return "suspicious", "%r into a bool" % v
        if flags in (1, 5) and prof.get("texts") and not num:
            return "suspicious", "enum value without a DS2 name"
        if num:
            lo, hi = float(num[0]), float(num[2])
            span = max(hi - lo, abs(hi), abs(lo), 1.0)
            if not lo - 2 * span <= float(v) <= hi + 2 * span:
                return "suspicious", "%r outside retail %g..%g" % (v, lo, hi)
        return "ok", "number"
    return "unproven", "no value"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("translated", nargs="+")
    ap.add_argument("--retail", required=True)
    ap.add_argument("--json")
    ap.add_argument("--classes")
    ap.add_argument("--show", action="store_true", help="print every suspicious value")
    a = ap.parse_args()
    retail = json.loads(Path(a.retail).read_text(encoding="utf-8"))["fields"]
    by_fid = collections.defaultdict(list)
    for k, p in retail.items():
        by_fid[k.split("|")[1]].append(p)
    want = set(a.classes.split(",")) if a.classes else None
    stats = collections.defaultdict(collections.Counter)
    bad = collections.defaultdict(collections.Counter)
    for path in a.translated:
        for e in json.loads(Path(path).read_text(encoding="utf-8"))["entities"]:
            for c in e["components"]:
                if c.get("synthesized"):
                    continue
                cls = c.get("ds1_record")
                if want and cls not in want:
                    continue
                for f in c.get("fields", []):
                    lvl = c.get("ds2_level") or ""
                    prof = retail.get("%s|%s" % (lvl, f["field_id"]))
                    if prof is None and by_fid.get(f["field_id"]):
                        ps = by_fid[f["field_id"]]
                        prof = max(ps, key=lambda p: p["n"])
                    verdict, why = judge(f, prof)
                    stats[cls][verdict] += 1
                    if verdict == "suspicious":
                        bad[cls]["%s[%d] %s: %s" % (cls, f["index"], f["cmd"], why)] += 1
    rows = sorted(stats.items(), key=lambda kv: -kv[1]["suspicious"])
    total = collections.Counter()
    for cls, s in rows:
        total.update(s)
        if s["suspicious"] or a.classes:
            print("%-30s ok %5d  suspicious %4d  unproven %4d" % (cls, s["ok"], s["suspicious"], s["unproven"]))
            if a.show:
                for k, n in bad[cls].most_common():
                    print("    %4d  %s" % (n, k))
    print("all classes: ok %d, suspicious %d, unproven %d" % (total["ok"], total["suspicious"], total["unproven"]))
    if a.json:
        Path(a.json).write_bytes(json.dumps({"classes": {k: dict(v) for k, v in stats.items()},
                                             "suspicious": {k: dict(v) for k, v in bad.items()}}, indent=1).encode("utf-8"))


if __name__ == "__main__":
    main()
