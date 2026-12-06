"""Convert a Dead Space 1 chapter into Dead Space 2 loose streams in one run.

Steps, in order (each logs, checks its output and stops the run on a failed check):
  geometry   ds1_to_ds2_geo.py batch            zone Mesh, MeshVolatile, Materials, textures, MetaModel
  collision  ds1_to_ds2_nav.py chapter --collision   zone collision (DS1 coordinates; the ZoneRender moves it)
  sets       ds1_level_zone.py streamsets + convert_ds1_streamsets.py   DS1 StreamSets as DS2 set definitions
  keys       zone stream identities (= DS1 TOC hashes) for the NAV names
  nav        ds1_to_ds2_nav.py chapter --translate --zone-keys   NAV at the moved position
  zones      make_ds1_zone_manifest.py per zone   stream manifests (needed by the lighting step)
  lighting   ds1_to_ds2_light.py batch           one LightTOC per zone, lights moved
  props      convert_props.py --all              static props with collision as extra ZoneRenders
  pack       make_ds1_chapter.py                 one TOC, root stream with the sets, one stream per zone, checks

A step is skipped when its marker in OUT/.steps is newer than every input (DS1 chapter files, the tools,
the markers of the steps it depends on) and its outputs exist; --force STEP reruns it and everything after.

  python tools/ds1_to_ds2_chapter.py [--chapter ch01_flt] [--translate -67,-283,51] [--out DIR] [--name ds1_ch01]
         [--force STEP] [--only STEP ...] [--dry-run]

The packed streams end up in OUT/pack/randomizer/ (NAME.str, NAME.toc, NAME/<zone>.str). Never writes into the
game folders.
"""
import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
DS3_TOOLS = HERE.parents[1] / "tools"
DS1_GAME = Path("W:/SteamLibrary/steamapps/common/Dead Space")
DS2_GAME = Path("D:/SteamLibrary/steamapps/common/Dead Space 2")
HELPERS = Path("E:/DS1_Work/ds1_to_ds2/streaming")          # zone adapter, chapter packer, sets, props
TEMPLATES = Path("E:/DS1_Work/ds1_to_ds2/geometry/scratch/ds2_templates")
STEPS = ["geometry", "collision", "sets", "keys", "nav", "zones", "lighting", "props", "pack"]
DEPENDS = {"geometry": [], "collision": [], "sets": ["geometry"], "keys": ["sets"], "nav": ["keys"],
           "zones": ["geometry", "collision", "nav", "sets"], "lighting": ["zones"], "props": ["geometry"],
           "pack": ["zones", "lighting", "props", "nav", "collision", "sets"]}
PY = [sys.executable, "-I"]


class Failed(Exception):
    pass


def log(step, msg, *a):
    print("[%s %s] %s" % (time.strftime("%H:%M:%S"), step, msg % a if a else msg), flush=True)


def run(step, cmd, logfile, ok_codes=(0,)):
    log(step, "run: %s", " ".join(str(c) for c in cmd))
    with open(logfile, "w", encoding="utf-8") as fh:
        r = subprocess.run([str(c) for c in cmd], stdout=fh, stderr=subprocess.STDOUT)
    if r.returncode not in ok_codes:
        tail = Path(logfile).read_text(encoding="utf-8", errors="replace")[-800:]
        raise Failed("%s exited with %d, see %s\n%s" % (step, r.returncode, logfile, tail))
    return r.returncode


def newest(paths):
    t = 0.0
    for p in paths:
        p = Path(p)
        if p.is_dir():
            for q in p.rglob("*"):
                if q.is_file():
                    t = max(t, q.stat().st_mtime)
        elif p.exists():
            t = max(t, p.stat().st_mtime)
    return t


class Pipeline:
    def __init__(self, a):
        self.a = a
        self.level = DS1_GAME / a.chapter / a.chapter
        self.chapter_str = DS1_GAME / a.chapter / (a.chapter + ".str")
        self.chapter_toc = DS1_GAME / a.chapter / (a.chapter + ".toc")
        self.out = Path(a.out)
        for game in (DS1_GAME, DS2_GAME):
            try:
                self.out.resolve().relative_to(game.resolve())
                raise SystemExit("refusing to write into a game folder: %s" % self.out)
            except ValueError:
                pass
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / ".steps").mkdir(exist_ok=True)
        (self.out / "logs").mkdir(exist_ok=True)
        self.t = a.translate.split(",")
        self.summary = {"chapter": a.chapter, "name": a.name, "translate": a.translate, "steps": {}}

    def d(self, name):
        return self.out / name

    def tools_for(self, step):
        return {"geometry": [HERE / "ds1_to_ds2_geo.py"], "collision": [HERE / "ds1_to_ds2_collision.py", HERE / "ds1_to_ds2_nav.py"],
                "sets": [DS3_TOOLS / "ds1_level_zone.py", HELPERS / "convert_ds1_streamsets.py"], "keys": [Path(__file__)],
                "nav": [HERE / "ds1_to_ds2_nav.py"], "zones": [HELPERS / "make_ds1_zone_manifest.py", HERE / "ds2_build_zone_stream.py"],
                "lighting": [HERE / "ds1_to_ds2_light.py"], "props": [HELPERS / "props/convert_props.py", HERE / "ds1_to_ds2_geo.py"],
                "pack": [HELPERS / "make_ds1_chapter.py", HERE / "ds2_build_zone_stream.py"]}[step]

    def fresh(self, step, outputs):
        marker = self.out / ".steps" / (step + ".json")
        if not marker.exists() or not all(Path(o).exists() for o in outputs):
            return False
        inputs = [self.level, self.chapter_toc] + self.tools_for(step) + [self.out / ".steps" / (d + ".json") for d in DEPENDS[step]]
        return marker.stat().st_mtime > newest(inputs)

    def done(self, step, info):
        self.summary["steps"][step] = info
        (self.out / ".steps" / (step + ".json")).write_bytes(json.dumps(info, indent=1).encode())

    def zone_archives(self):
        keep = []
        for p in sorted(self.level.rglob("*.str")):
            s = p.stem.lower()
            if s.startswith(("le_", "global_")):
                continue
            keep.append(p)
        return keep

    def geo_zones(self):
        return sorted(p.name for p in self.d("geometry").iterdir() if (p / "manifest.json").exists())

    # --- steps -----------------------------------------------------------------------------------------
    def step_geometry(self):
        archives = self.zone_archives()
        run("geometry", PY + [HERE / "ds1_to_ds2_geo.py", "batch", self.d("geometry")] + archives + ["--template-dir", TEMPLATES],
            self.d("logs/geometry.log"))
        rows = json.loads((self.d("geometry") / "batch_summary.json").read_text())
        errors = {r["zone"]: r["error"] for r in rows if "error" in r}
        zones = self.geo_zones()
        if not zones:
            raise Failed("geometry: no zone converted")
        bad = [z for z in zones if json.loads((self.d("geometry") / z / "manifest.json").read_text()).get("problems")]
        return {"archives": len(archives), "zones": len(zones), "not_converted": errors, "zones_with_problems": bad}

    def step_collision(self):
        rc = run("collision", PY + [HERE / "ds1_to_ds2_nav.py", "chapter", self.level, self.d("collision"), "--collision",
                                    "--cache", self.d("cache")], self.d("logs/collision.log"), ok_codes=(0, 1))
        zones = self.geo_zones()
        have = [z for z in zones if (self.d("collision") / z / "opt_collision1.hka.win").exists()]
        failed, warned = [], []
        for z in have:
            r = json.loads((self.d("collision") / z / "nav_report.json").read_text())
            for c in r.get("collision") or []:
                if c.get("ok"):
                    continue
                geo = c.get("geometry") or {}
                # same piece count and under 1 % of the pieces off by more than the 1 mm check tolerance:
                # welding rounding, reported but not fatal; packfile problems or lost pieces are
                small = (not c.get("problems") and geo.get("pieces_out") == geo.get("pieces_in")
                         and geo.get("missing", 0) <= 0.01 * max(1, geo.get("pieces_in", 0)))
                (warned if small else failed).append("%s: %s %s" % (z, c["file"], geo))
        if failed:
            raise Failed("collision: files that did not validate: %s" % failed)
        return {"exit_code": rc, "zones_with_collision": len(have), "zones_without": sorted(set(zones) - set(have)),
                "warnings": warned}

    def step_sets(self):
        unpacked = self.d("ds1_chapter_unpacked")
        sys.path.insert(0, str(DS3_TOOLS))
        import ds1_level_zone  # noqa: E402
        ds1_level_zone.unpack(self.chapter_str, unpacked)
        groups = sorted((unpacked / "SimGroup").glob("*.simgroup.bin"))
        if not groups:
            raise Failed("sets: the chapter archive has no SimGroup")
        # the chapter's own group is named after the identity of <chapter>\<chapter>
        sys.path.insert(0, str(HERE))
        import ds2_build_zone_stream as z  # noqa: E402
        keys = {e["name"].lower(): e["key"] for e in z.Toc.read(self.chapter_toc.read_bytes()).entries}
        own = keys.get(("%s/%s" % (self.a.chapter, self.a.chapter)).replace("/", chr(92)).lower())
        named = [g for g in groups if own is not None and ("0x%08X" % own).lower() in g.name.lower()]
        group = named[0] if named else max(groups, key=lambda p: p.stat().st_size)
        raw = self.d("ds1_streamsets.json")
        with open(raw, "w", encoding="utf-8") as fh:
            r = subprocess.run(PY + [str(DS3_TOOLS / "ds1_level_zone.py"), "streamsets", str(group), "--toc", str(self.chapter_toc),
                                     str(DS1_GAME / "global_assets")], stdout=fh, stderr=subprocess.PIPE, text=True)
        if r.returncode:
            raise Failed("sets: streamsets failed: %s" % r.stderr[-500:])
        run("sets", PY + [HELPERS / "convert_ds1_streamsets.py", raw, "-o", self.d("sets.json"), "--zones"] + self.geo_zones(),
            self.d("logs/sets.log"))
        sets = json.loads(self.d("sets.json").read_text())
        if sets["identity_clashes_with_ds2"]:
            raise Failed("sets: DS1 zone identities clash with DS2: %s" % sets["identity_clashes_with_ds2"])
        return {"chapter_simgroup": group.name, "sets": len(sets["sets"]), "zones_named": len(sets["zone_guids"]), "report": sets["report"]}

    def step_keys(self):
        sys.path.insert(0, str(HERE))
        import ds2_build_zone_stream as z  # noqa: E402
        toc = z.Toc.read(self.chapter_toc.read_bytes())
        keys = {e["name"].split("\\")[-1]: e["key"] for e in toc.entries}
        sets = json.loads(self.d("sets.json").read_text())
        out, missing = {}, []
        for zone in self.geo_zones():
            if zone in sets["zone_guids"]:
                out[zone] = "0x%08X" % z.stream_hash(z.guid_words(sets["zone_guids"][zone]))
            elif zone in keys:
                out[zone] = "0x%08X" % keys[zone]
            else:
                missing.append(zone)
        if missing:
            raise Failed("keys: no DS1 GUID or TOC entry for %s" % missing)
        for zone, k in out.items():
            if zone in keys and int(k, 16) != keys[zone]:
                raise Failed("keys: %s GUID hash %s differs from the DS1 TOC hash %08X" % (zone, k, keys[zone]))
        self.d("zone_keys.json").write_bytes(json.dumps(out, indent=1).encode())
        return {"zones": len(out)}

    def step_nav(self):
        rc = run("nav", PY + [HERE / "ds1_to_ds2_nav.py", "chapter", self.level, self.d("nav"), "--translate"] + self.t +
                 ["--zone-keys", self.d("zone_keys.json"), "--cache", self.d("cache")], self.d("logs/nav.log"), ok_codes=(0, 1))
        navs = {z: list((self.d("nav") / z).glob("*.navcollection.xml.win")) for z in self.geo_zones()}
        errors = []
        for z in self.geo_zones():
            rep = self.d("nav") / z / "nav_report.json"
            if rep.exists() and "nav_error" in json.loads(rep.read_text()):
                errors.append(z)
        if errors:
            raise Failed("nav: errors in %s, see %s" % (errors, self.d("logs/nav.log")))
        return {"exit_code": rc, "zones_with_nav": sum(1 for v in navs.values() if v),
                "zones_without_nav": sorted(z for z, v in navs.items() if not v)}

    def zone_args(self):
        return ["--translate=" + self.a.translate, "--ds1-guid", self.d("sets.json"), "--chapter", self.a.name,
                "--geo-root", self.d("geometry"), "--col-root", self.d("collision"), "--nav-root", self.d("nav"),
                "--ds1-toc", self.chapter_toc]

    def step_zones(self):
        failed = []
        for zone in self.geo_zones():
            try:
                run("zones", PY + [HELPERS / "make_ds1_zone_manifest.py", zone, "--out", self.d("zones")] + self.zone_args(),
                    self.d("logs/zones_%s.log" % zone))
            except Failed as e:
                failed.append(str(e)[:300])
        if failed:
            raise Failed("zones: %s" % failed)
        return {"manifests": len(self.geo_zones())}

    def step_lighting(self):
        rc = run("lighting", PY + [HERE / "ds1_to_ds2_light.py", "batch", self.d("geometry"), "-o", self.d("lighting"),
                                   "--manifests", self.d("zones"), "--chapter", self.chapter_str], self.d("logs/lighting.log"),
                 ok_codes=(0, 1))
        s = json.loads((self.d("lighting") / "batch_summary.json").read_text())
        if s["failed"]:
            raise Failed("lighting: %s" % s["failed"])
        return {"exit_code": rc, "zones": len(s["zones"]), "lights": sum(z["lights"] for z in s["zones"]),
                "zones_with_problems": [z["zone"] for z in s["zones"] if z["problems"]]}

    def step_props(self):
        run("props", PY + [HELPERS / "props/convert_props.py", "--all", "--translate=" + self.a.translate, "--level", self.level,
                           "--geo-root", self.d("geometry"), "--out-root", self.d("props")], self.d("logs/props.log"))
        reps = [json.loads(p.read_text()) for p in sorted(self.d("props").glob("*/report.json"))]
        failed = [l for l in self.d("logs/props.log").read_text().splitlines() if " failed: " in l]
        if failed:
            raise Failed("props: %s" % failed)
        return {"zones": len(reps), "placements": sum(r["placements"] for r in reps),
                "with_collision": sum(r["with_collision"] for r in reps), "skipped": sum(len(r["skipped"]) for r in reps),
                "interactive": sum(len(r["interactive"]) for r in reps)}

    def step_pack(self):
        run("pack", PY + [HELPERS / "make_ds1_chapter.py", "--out", self.out, "--build-name", "pack", "--chapter-name", self.a.name,
                          "--sets", self.d("sets.json"), "--translate=" + self.a.translate, "--geo-root", self.d("geometry"),
                          "--col-root", self.d("collision"), "--nav-root", self.d("nav"), "--light-root", self.d("lighting"),
                          "--props-root", self.d("props"), "--ds1-toc", self.chapter_toc], self.d("logs/pack.log"))
        chk = json.loads((self.out / "chapter_check_pack.json").read_text())
        if chk["zones_with_problems"] or chk["verify_errors"]:
            raise Failed("pack: %d zones with problems, verify %s (see chapter_check_pack.json)" % (chk["zones_with_problems"], chk["verify_errors"][:3]))
        return {"toc": chk["toc"], "toc_entries": chk["toc_entries"], "zones": len(chk["zones_built"]), "sets": chk["sets"]}

    OUTPUTS = {"geometry": ["geometry/batch_summary.json"], "collision": ["collision/chapter_report.json"],
               "sets": ["sets.json"], "keys": ["zone_keys.json"], "nav": ["nav/chapter_report.json"], "zones": ["zones"],
               "lighting": ["lighting/batch_summary.json"], "props": ["props"], "pack": ["chapter_check_pack.json"]}

    def go(self):
        forced = STEPS.index(self.a.force) if self.a.force else None
        for i, step in enumerate(STEPS):
            if self.a.only and step not in self.a.only:
                continue
            outputs = [self.out / o for o in self.OUTPUTS[step]]
            if (forced is None or i < forced) and self.fresh(step, outputs):
                log(step, "up to date, skipped")
                self.summary["steps"][step] = dict(json.loads((self.out / ".steps" / (step + ".json")).read_text()), skipped=True)
                continue
            if self.a.dry_run:
                log(step, "would run")
                continue
            t0 = time.time()
            try:
                info = getattr(self, "step_" + step)()
            except Failed as e:
                log(step, "FAILED: %s", e)
                self.summary["failed"] = {"step": step, "reason": str(e)[:2000]}
                self.write_summary()
                return 1
            info["seconds"] = round(time.time() - t0, 1)
            self.done(step, info)
            log(step, "ok %s", json.dumps(info)[:600])
        self.write_summary()
        return 0

    def write_summary(self):
        (self.out / "pipeline_summary.json").write_bytes(json.dumps(self.summary, indent=1).encode())
        log("summary", "%s", json.dumps(self.summary, indent=1)[:3000])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--chapter", default="ch01_flt", help="DS1 chapter folder in the DS1 install")
    ap.add_argument("--translate", default="-67,-283,51", help="x,y,z: where the chapter goes in the DS2 world")
    ap.add_argument("--name", help="DS2 chapter name (default ds1_chNN from the chapter folder)")
    ap.add_argument("--out", help="output folder (default E:/DS1_Work/ds1_to_ds2/streaming/<name>/pipeline)")
    ap.add_argument("--force", choices=STEPS, help="rerun this step and every step after it")
    ap.add_argument("--only", nargs="*", choices=STEPS)
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    a.name = a.name or "ds1_" + a.chapter.split("_")[0]
    a.out = a.out or str(HELPERS / a.name / "pipeline")
    return Pipeline(a).go()


if __name__ == "__main__":
    sys.exit(main())
