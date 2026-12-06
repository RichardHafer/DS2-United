"""Dead Space 2 install paths shared by the offline tools.

Set DS2_GAME_DIR to point the tools at another install, DS2_MODDING_TOOLS to use
another copy of ds2str.py and the other stream tools (they ship in this folder),
and DS2_EMOTE_SOURCES for the emote library.
"""
import os
from pathlib import Path

GAME_DIR = Path(os.environ.get("DS2_GAME_DIR") or "D:/SteamLibrary/steamapps/common/Dead Space 2")
MODDING_TOOLS = Path(os.environ.get("DS2_MODDING_TOOLS") or Path(__file__).resolve().parent)
WORK = GAME_DIR / "work"
# the emote library: emotes.tsv and the converted clips in library/ (private motion data)
EMOTE_SOURCES = Path(os.environ.get("DS2_EMOTE_SOURCES") or "E:/DS1_Work/emote_sources")
