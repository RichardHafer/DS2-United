"""Swap the SimGroup payload of one zone stream in a built chapter and rebuild the chapter TOC.

Post-process for ds2_build_zone_stream.py output (that file is not touched):
  python -I tools/ds2_swap_simgroup.py SRC_RANDOMIZER_DIR DST_RANDOMIZER_DIR \
      --zone ds1_ch01/workshop_z01.str --simgroup NEW.SimGroup --toc ds1_ch01.toc

Every other file is copied byte for byte. The zone stream is rewritten with the packer's
Writer (same chunk and block rules); its SimGroup SHDR keeps every word but the payload
size. The TOC entry of the zone gets the new content size via the packer's Toc class.
The unchanged rewrite of the source stream must reproduce it exactly, else nothing is written.
"""
import argparse
import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402

SHDR_SIZE_AT = 32   # payload size inside the SHDR body ("RDHS", w4, u16, u16, type, guid, size)


def rewrite(path, replace=None):
    """The stream rebuilt from its assets; replace = {asset type: new payload}."""
    _, items = zs.read_assets(path)
    w = zs.Writer()
    sizes = []
    swapped = 0
    for it in items:
        shdr, payload = bytes(it["shdr"]), it["payload"]
        if replace and it["meta"]["type"] in replace:
            payload = replace[it["meta"]["type"]]
            shdr = shdr[:SHDR_SIZE_AT] + struct.pack("<I", len(payload)) + shdr[SHDR_SIZE_AT + 4:]
            swapped += 1
        w.chunk(shdr)
        if payload:
            w.sdat(zs.pad4(payload))
        sizes.append(len(payload))
    return w.finish(), sum(sizes), swapped


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--zone", required=True, help="zone stream path relative to src")
    ap.add_argument("--simgroup", required=True)
    ap.add_argument("--toc", required=True, help="chapter TOC path relative to src")
    args = ap.parse_args()
    src, dst = Path(args.src), Path(args.dst)
    for g in (zs.GAME_DIR if hasattr(zs, "GAME_DIR") else None, Path(r"W:/SteamLibrary/steamapps/common/Dead Space")):
        if g and str(dst.resolve()).lower().startswith(str(Path(g).resolve()).lower()):
            raise SystemExit("refusing to write into a game folder")
    zone_src = src / args.zone
    original = zone_src.read_bytes()
    again, old_content, _ = rewrite(zone_src)
    if again != original:
        raise SystemExit("rewriting %s unchanged does not reproduce it; layout rules differ" % zone_src)
    new_sg = Path(args.simgroup).read_bytes()
    data, new_content, swapped = rewrite(zone_src, {"SimGroup": new_sg})
    if swapped != 1:
        raise SystemExit("expected one SimGroup in %s, found %d" % (zone_src, swapped))
    zs.validate_layout(data)

    toc = zs.Toc.read((src / args.toc).read_bytes())
    stem = Path(args.zone).stem.lower()
    hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
    if len(hits) != 1:
        raise SystemExit("TOC: %d entries for %s" % (len(hits), stem))
    entry = hits[0]
    if entry["size"] != old_content:
        raise SystemExit("TOC content size %d differs from the source payload sum %d" % (entry["size"], old_content))
    ident = struct.unpack_from("<I", new_sg, 0x2C)[0]
    if ident != entry["key"]:
        raise SystemExit("SimGroup identity %08X, TOC identity %08X" % (ident, entry["key"]))
    entry["size"] = new_content
    toc_data = toc.write()

    for f in sorted(src.rglob("*")):
        if f.is_file():
            out = dst / f.relative_to(src)
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(f, out)
    (dst / args.zone).write_bytes(data)
    (dst / args.toc).write_bytes(toc_data)
    print("%s: %d -> %d bytes, content %d -> %d, TOC %s %08X" % (args.zone, len(original), len(data), old_content,
                                                              new_content, entry["name"], entry["key"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
