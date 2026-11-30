# Offline tools: setup

The plugin, the configurator and MarkerPatch United build from a clean clone (see the README). This
page is for the Python tools under `tools/` that read and write the game's data.

## What you need

- Python 3.12 and `pip install -r tools/requirements.txt`.
- Dead Space 2 (Steam build). The tools look for it at `DS2_GAME_DIR`, else at
  `D:/SteamLibrary/steamapps/common/Dead Space 2` (`tools/ds2_paths.py`).

## The stream tools

| file | what |
|---|---|
| `tools/ds2str.py` | reads `.str` stream sets (chunks, SHDR descriptors, RefPack and LZX payloads) and converts Xbox 360 streams to PC |
| `tools/ds2big.py` | lists, extracts, replaces and rebuilds the `.DAT` (BIGH) archives |
| `tools/tg4extract.py` | pulls textures out of `tg4h`/`tg4d` pairs |
| `tools/ds2lzx/ds2lzx.c` | the small C wrapper `ds2str.py` calls for Xbox 360 LZX chunks; build it into `tools/ds2lzx.dll` against libmspack (LGPL 2.1) if you need Xbox data, PC streams never load it |

Most tools import `ds2str` from `tools/`. `DS2_MODDING_TOOLS` points them at another copy.

## Extracted data

Many tools read the game's archives unpacked into `<game>/work/` and a catalog under `analysis/`.
Both are game data and stay out of the repository.

1. Unpack the archives, one folder per `.DAT`:
   `python tools/ds2big.py extract "<game>/DS2DAT9.DAT" -o "<game>/work/ds2dat9"` (and the others you need).
2. Build the catalog of every record: `python tools/catalog_assets.py "<game>/work" --tool-dir tools
   --output analysis/catalog --dictionary <name dictionary>`. The name dictionary turns hashes back
   into names; `tools/build_symbol_dictionary.py` makes one from a Dead Space 2 debug PDB through a
   DIA helper, neither of which is in this repository.

## What a fork cannot rebuild

The enemy pool and the other `randomizer\*.str` streams ship with each release. Rebuilding them
(`tools/variant_pack.py build`) needs `variants/packs` and `variants/anims`, which are not in the
repository: the packs carry game-derived files and some animation clips are private. Take the streams
from a release instead.

A few research tools also import dump and memory helpers (`analyze_minidump`, `memscan`, `dmpread`,
`dump_scan`, `dia`) that are not part of this repository; nothing in the build depends on them.
