"""Test for ds1_to_ds2_audio.py mainmix on built level roots.

    python -I tools/test_ds1_to_ds2_mainmix.py <scratch dir> ROOT.str [ROOT.str ...]

For every root:
  * the root SimGroup rebuilds byte exact (full field kinds, or the StreamSet packer layout)
  * mainmix adds exactly the 9 mix records, every old record keeps its fields, matrix and components
  * only the root descriptor's content size changes in the TOC, and the new root verifies against it
  * a second run on the output is refused
"""
import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_audio as audio  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402


def group_of(path):
    _, items = zs.read_assets(path)
    assert len(items) == 1 and items[0]["meta"]["type"] == "SimGroup", path
    return sw.read_group(items[0]["payload"])


def run(root, out):
    a = argparse.Namespace(root=str(root), toc=None, out=str(out), skip_zones=True, check_retail=False)
    return audio.cmd_mainmix(a)


def main():
    scratch = Path(sys.argv[1])
    failures = 0
    for k, root in enumerate(Path(p) for p in sys.argv[2:]):
        out = scratch / ("mainmix_%d" % k)
        try:
            assert run(root, out) == 0, "mainmix reported problems"
            before, after = group_of(root), group_of(out / root.name)
            old, new = audio.mix_view(before), audio.mix_view(after)
            assert new[:len(old)] == old, "old records changed"
            added = new[len(old):]
            assert len(added) == sum(1 + len(s[2]) for s in audio.MIX_STEPS), "wrong number of mix records"
            assert sw.write_group(after) == zs.read_assets(out / root.name)[1][0]["payload"], "output does not rebuild"
            t0 = (root.with_suffix(".toc")).read_bytes()
            t1 = (out / root.with_suffix(".toc").name).read_bytes()
            assert len(t0) == len(t1) and len([i for i in range(len(t0)) if t0[i] != t1[i]]) <= 4, "TOC changed beyond the root size"
            assert not zs.verify(out / root.name, out / root.with_suffix(".toc").name, quiet=True)["errors"]
            try:
                run(out / root.name, scratch / ("mainmix_%d_again" % k))
                raise AssertionError("second run was not refused")
            except SystemExit as e:
                assert "already holds" in str(e), e
            print("ok  %s: %d records + %d" % (root, len(old), len(added)))
        except AssertionError as e:
            failures += 1
            print("FAIL %s: %s" % (root, e))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
