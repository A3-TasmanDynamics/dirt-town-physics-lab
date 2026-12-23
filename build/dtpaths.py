"""Where Dirt Town lives on this computer: the game folder (from Steam's library list) and the player's profile folder
(%APPDATA%\\Dirt Town\\<Steam account>). Set DIRT_TOWN_DIR or DIRT_TOWN_PROFILE to choose others."""
from __future__ import annotations

import os
import re
from pathlib import Path


def _steam_dir() -> Path:
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'Software\Valve\Steam') as k:
            return Path(winreg.QueryValueEx(k, 'SteamPath')[0])
    except OSError:
        return Path(r'C:\Program Files (x86)\Steam')


def game_dir() -> Path | None:
    """The folder that holds dirttown.exe, or None."""
    env = os.environ.get('DIRT_TOWN_DIR')
    if env:
        return Path(env)
    steam = _steam_dir()
    libraries = [steam]
    vdf = steam / 'steamapps' / 'libraryfolders.vdf'
    if vdf.is_file():
        libraries += [Path(p.replace('\\\\', '\\')) for p in re.findall(r'"path"\s+"([^"]+)"', vdf.read_text('utf-8', 'replace'))]
    for lib in libraries:
        d = lib / 'steamapps' / 'common' / 'Dirt Town'
        if (d / 'dirttown.exe').is_file():
            return d
    return None


def profile_dir() -> Path | None:
    """%APPDATA%\\Dirt Town\\<Steam account>: the most recently used account folder, or None."""
    env = os.environ.get('DIRT_TOWN_PROFILE')
    if env:
        return Path(env)
    root = Path(os.environ.get('APPDATA', '')) / 'Dirt Town'
    accounts = [p for p in root.glob('*') if p.is_dir() and p.name.isdigit()] if root.is_dir() else []
    return max(accounts, key=lambda p: p.stat().st_mtime) if accounts else None


def loader_log() -> Path:
    """The mod loader's log, mods\\modloader.log in the game folder."""
    return (game_dir() or Path('.')) / 'mods' / 'modloader.log'


if __name__ == '__main__':
    print('game   ', game_dir())
    print('profile', profile_dir())
