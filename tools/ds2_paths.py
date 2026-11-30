"""Dead Space 2 install paths shared by the offline tools.

Set DS2_GAME_DIR to point the tools at another install, and DS2_MODDING_TOOLS to
use another copy of ds2str.py and the other stream tools (they ship in this folder).
"""
import os
from pathlib import Path

GAME_DIR = Path(os.environ.get("DS2_GAME_DIR") or "D:/SteamLibrary/steamapps/common/Dead Space 2")
MODDING_TOOLS = Path(os.environ.get("DS2_MODDING_TOOLS") or Path(__file__).resolve().parent)
WORK = GAME_DIR / "work"
