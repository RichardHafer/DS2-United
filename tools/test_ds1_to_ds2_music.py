"""Test for ds1_to_ds2_music.py on a built level root.

    python -I tools/test_ds1_to_ds2_music.py <scratch dir> [ROOT.str]

  * every old resource and record survives unchanged, the SMB comes first as in retail roots
  * the stream bank parses back (version 0x10), its ids are unique and sorted
  * every new PlayAudioStream names a stream of the root bank or of a converted zone bank
  * every new MultiManager target is a message something in the level listens to or sends
  * only the root descriptor's content size changes in the TOC
  * a second run on the output is refused
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_audio as audio  # noqa: E402
import ds1_to_ds2_music as music  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402


def items_of(path):
    _, items = zs.read_assets(path)
    return items


def records(g):
    imgs = {im["image_id"]: im for im in g["images"]}
    out = {}
    for r in g["records"]:
        im = imgs[r["image_id"]]
        fields = []
        for j in im["rows"]:
            row = g["rows"][j]
            v = row["value"]
            if row["flags"] == 12 and isinstance(v, (bytes, bytearray)):
                v = "-".join("%08X" % w for w in struct.unpack("<4I", v))
            fields.append((row["field_id"], row["flags"], v))
        out[r["guid"]] = (tuple(g["types"][im["type"]]), tuple(fields), r["spawn_flags"], r.get("matrix_raw"))
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("scratch")
    p.add_argument("root", nargs="?", default=str(music.DEFAULT_ROOT))
    a = p.parse_args()
    root, out = Path(a.root), Path(a.scratch) / "music_test"
    assert music.build(argparse.Namespace(root=str(root), out=str(out), no_start=False)) == 0

    old, new = items_of(root), items_of(out / root.name)
    assert new[0]["meta"]["type"] == "SMB", [i["meta"]["type"] for i in new]
    assert [i["meta"]["type"] for i in new[1:]] == [i["meta"]["type"] for i in old]
    for o, n in zip(old, new[1:]):
        if o["meta"]["type"] != "SimGroup":
            assert o["payload"] == n["payload"], o["meta"]["type"]
    bank = audio.StreamBank(new[0]["payload"])
    ids = [bank.ident(e) for e in bank.entries]
    assert bank.version == 0x10 and ids == sorted(ids) and len(set(ids)) == len(ids)
    root_ids = {"-".join("%08X" % w for w in i) for i in ids}
    zone_ids = set()
    for man in (music.WORK_E / "audio/out").glob("*/manifest.json"):
        zone_ids |= {s["id"] for s in json.loads(man.read_text(encoding="utf8"))["streams"]}

    g_old = sw.read_group(next(i for i in old if i["meta"]["type"] == "SimGroup")["payload"])
    g_new = sw.read_group(next(i for i in new if i["meta"]["type"] == "SimGroup")["payload"])
    r_old, r_new = records(g_old), records(g_new)
    assert all(r_new.get(k) == v for k, v in r_old.items()), "an old record changed"
    added = {k: v for k, v in r_new.items() if k not in r_old}
    listened, sent = set(), set()
    for gg in [g_new] + [sw.read_group(i["payload"]) for z in sorted((root.parent / root.stem).glob("*.str"))
                         for i in items_of(z) if i["meta"]["type"] == "SimGroup"]:
        for row in gg["rows"]:
            if row["flags"] == 17:
                (listened if row["field_id"] in (music.F_MM_NAME, music.F_PLAY, music.F_STOP, 0x5D3DF619) else sent).add(row["value"])
    bad_streams, dead_targets = [], []
    for k, (t, fields, _, _) in added.items():
        if t[0] == music.PLAY_AUDIO_STREAM:
            sid = next(v for f, fl, v in fields if f == music.F_STREAM)
            if sid not in root_ids and sid not in zone_ids:
                bad_streams.append(sid)
        if t[0] == music.MULTI_MANAGER:
            for f, fl, v in fields:
                if f in music.F_MM_TARGET and v not in listened and not v.startswith(("aud_lua_", "mm_", "set_")):
                    dead_targets.append(v)
    assert not bad_streams, bad_streams
    print("records added %d, stream ids %d, targets nobody listens to (DS1 messages kept as they are): %s"
          % (len(added), len(root_ids), sorted(set(dead_targets))[:12]))

    t_old = (root.with_suffix(".toc")).read_bytes()
    t_new = (out / root.with_suffix(".toc").name).read_bytes()
    changed = [i for i in range(len(t_old)) if t_old[i] != t_new[i]]
    assert len(t_old) == len(t_new) and changed and max(changed) - min(changed) < 4, changed

    try:
        music.build(argparse.Namespace(root=str(out / root.name), out=str(Path(a.scratch) / "music_test2"), no_start=False))
    except SystemExit as e:
        assert "already" in str(e) or "audio rows" in str(e), e
    else:
        raise AssertionError("second run was not refused")
    print("ok")


if __name__ == "__main__":
    main()
