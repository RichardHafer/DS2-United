"""DS1 field values outside what retail DS2 uses for the same class and field, brought into the retail range.

  python -I tools/ds2_value_norms.py check LEVEL_DIR [--map ds1_ch01]
  python -I tools/ds2_value_norms.py fix   (same arguments)

Only rules with direct retail evidence are listed in RULES.
"""
import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

# (class, field, lowest or None, highest or None): values outside are clamped.
# Switch targeting priority: DS1 uses 10 and 15 on elevator and tram call panels so they win over things
# near them; retail Switches use 2..3 (41 records), and DS2's own port of the DS1 ch01 elevator panel
# (ch08_ish lifta_z01, 2.1 m from DS1's 4BC798EF that has 15) uses 3. Pickups use 8..16 in DS2, so 15 would
# let a panel steal the use prompt from an item lying next to it. DS1's 1 stays: DS1 doors use 1 as well,
# so the order between doors and panels is kept.
RULES = [("Switch", "CMD_SetTargetingPriority", None, 3)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--map", default="ds1_ch01")
    a = ap.parse_args()
    level = Path(a.level)
    rules = {(sw.sdbm(c), sw.sdbm(f)): (c, f, lo, hi) for c, f, lo, hi in RULES}
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    found = []
    for f in [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")):
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) != 1:
            continue
        g = sw.read_group(sgs[0]["payload"])
        by = {im["image_id"]: im for im in g["images"]}
        changed = 0
        for r in g["records"]:
            im = by.get(r["image_id"])
            if im is None:
                continue
            cls = g["types"][im["type"]][0]
            for k, j in enumerate(im["rows"]):
                x = g["rows"][j]
                rule = rules.get((cls, x["field_id"]))
                if not rule or not isinstance(x["value"], int):
                    continue
                v = x["value"] - (1 << 32) if x["value"] >= 1 << 31 else x["value"]
                lo = v if rule[2] is None else rule[2]
                hi = v if rule[3] is None else rule[3]
                if lo <= v <= hi:
                    continue
                new = min(max(v, lo), hi)
                found.append("%s %s %s.%s %d -> %d" % (f.name, r["guid"], rule[0], rule[1], v, new))
                if a.cmd == "fix":
                    # a row of its own, in case another image shares this one
                    im["rows"][k] = len(g["rows"])
                    g["rows"].append(dict(x, value=new & 0xFFFFFFFF, desc=0xFFFF))
                    changed += 1
        if changed:
            payload = sw.write_group(g)
            if sw.write_group(sw.read_group(payload)) != payload:
                raise SystemExit("%s: group does not read back" % f.name)
            data, content = gaps.rewrite_stream(f, payload)
            zs.validate_layout(data)
            f.write_bytes(data)
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == f.stem.lower()]
            if len(hits) != 1:
                raise SystemExit("%s: %d TOC entries" % (f.name, len(hits)))
            hits[0]["size"] = content
    if a.cmd == "fix" and found:
        toc_path.write_bytes(toc.write())
    for x in found:
        print("  " + x)
    print("values outside the retail range: %d%s" % (len(found), " (clamped)" if a.cmd == "fix" else ""))
    return 1 if a.cmd == "check" and found else 0


if __name__ == "__main__":
    sys.exit(main())
