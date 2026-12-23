# Physics Lab for Dirt Town

Physics Lab shows the real physics of whatever you drive, read from the game itself. That covers the game's own machines and mods alike. It's made for tuning vehicle mods. It needs no Mod Loader: it's a single file, `XInput1_4.dll`, that goes next to the game.

**Works on:** Dirt Town 0.2.0, build 8bc760ee0dcf, only.

**Download:** version 0.6.0-beta.2, on the [releases page](https://github.com/A3-TasmanDynamics/dirt-town-physics-lab/releases). It's a beta.

## What it does

- **The panel.** It stays hidden until you press Insert. Each press turns its pages: Loads, Motion, Wheels, Bodies, then hidden again.
  - Each wheel's load, spin, slip, suspension travel and tyre forces.
  - Weight split front/rear and left/right, and load transfer.
  - Speed, g-forces, slip angles, tractive force and power at the wheels.
  - The Bodies page (each physics body's mass and centre of mass) shows "-" on this game build for now: Physics Lab doesn't find them there yet.
- **Tare** (Home). Stand still on level ground and press it, and loads and travel count from there. If you haven't, it tares itself after 6 seconds standing still.
- **Record** (End). Starts and stops a CSV at 20 samples a second, in `physics_lab_telemetry` next to the game.
- **Diff lock**, for vehicle mods. If a truck's item has a `[[control]]` named `diff_lock` (a toggle with a key) and a `[[road_drive]]`, that key locks its rear drive wheels together, the way a tandem-drive truck's diff locks do. The Volvo FMX's K switch uses it.
  - **Going in:** be at 40 km/h or less, with no wheels spinning, and ease off the throttle. Until then it waits, and a slip at the top of the screen says what for.
  - **Locked:** the rear drive wheels all turn at the same speed, so none can spin on its own. The truck pushes wide in turns. The game always turns a truck's driven axles together, lock or not; what the lock adds is joining left to right on the rear axles. On a 6x6 the front diff stays open, so it still steers.
  - **Coming out:** press the key again. It stays in while the driveline is wound up: roll straight and ease off to let it out. Over 40 km/h it drops out by itself, and goes back in under 35 if the switch is still on.
  - It adds no grip. If every driven wheel is short of grip, they all spin together.

Physics Lab changes two calls in the game's code: one so that it can draw its panel, one for the diff lock. While a diff lock is in, it also sets the speed and drive torque of the driven wheels of the truck you're in. Otherwise it only reads the game's memory.

## Install

1. Close the game.
2. In Steam, right-click Dirt Town, then **Manage > Browse local files**. That opens the folder with `dirttown.exe`.
3. Copy `XInput1_4.dll` from the release zip into that folder. The other files in the zip don't need to go anywhere.
4. Start the game, get in a machine and press Insert. The panel shows on the right.

At the first start Physics Lab writes `physics_lab.ini` (its settings) and `physics_lab.log` next to the game.

**Another mod already has an `XInput1_4.dll` there?** Don't overwrite it: the two mods can't both use that name. Your controllers keep working either way, since Physics Lab passes them on to Windows' own XInput.

## Settings

`physics_lab.ini`, next to the game. It's read again within a second of a change, so you can edit it while you play.

| Setting | Default | What it does |
|---|---|---|
| `panel` | `Insert` | show the panel (it starts hidden), then its next page, then hide it |
| `tare` | `Home` | take the loads standing now as the empty ones |
| `record` | `End` | start or stop a recording |
| `panel side` | `right` | `right` or `left` |
| `diff lock` | `item` | `item` uses the key of the truck's own `diff_lock` toggle. Set a key here instead if you rebound it in the game. |

Keys are Dear ImGui key names (`Insert`, `Home`, `End`, `F5`, `PageUp`, `Keypad5` ...). `none` turns a key off.

## After a game update

Physics Lab works only on the game build named above. At each start it checks the game's code first, and on any other build it stays off: `physics_lab.log` says `not game ... off`, and your controllers still work. Wait for a Physics Lab update for the new build.

## Remove it

Close the game and delete `XInput1_4.dll` from the game folder. `physics_lab.ini`, `physics_lab.log` and `physics_lab_telemetry` can go too.

## Problems

- **No panel:** look at `physics_lab.log` next to the game. `frame hooked` means it's running. Anything else says why it's off.
- **"No wheels or physics bodies found on this machine":** it didn't find this machine's wheels. Please report it with your `physics_lab.log` and the machine's name.
- **Antivirus:** some antivirus programs flag DLLs like this one. It's unsigned, has a Windows file name and changes two calls in the game. Check your download against `SHA256SUMS.txt` on the release page.

## Building from source

- Visual Studio's C++ tools (x64).
- `third_party\imgui-1.92.9-docking`: Dear ImGui 1.92.9, docking branch ([v1.92.9-docking](https://github.com/ocornut/imgui/tree/v1.92.9-docking)). It must be exactly this version: the panel uses the game's own Dear ImGui.
- `third_party\DirtTownModLoader_sdk`: `modloader.h`, `paper.h` and `imconfig_game.h` from the Dirt Town Mod Loader's [SDK](https://github.com/veilednet/DirtTownModLoader/tree/HEAD/sdk). Only these headers are used; the loader itself isn't needed.
- Run `codemod\build_standalone.ps1`. It writes `out\standalone\XInput1_4.dll`, and `build\install_standalone.ps1` installs it. It finds the game through Steam, refuses another mod's `XInput1_4.dll`, and takes `-Check` or `-Remove`.
- `codemod\standalone.cpp` lists every address Physics Lab uses on this build and how each was found. `build\re8` holds the read-only tools that found them (`build\re\scan_wheels.py` is the process reader they use).

## Licence

MIT: see `LICENSE`. It includes Dear ImGui and parts of the Dirt Town Mod Loader, both MIT: see `THIRD_PARTY_NOTICES.txt`.

Fan-made: not affiliated with the makers of Dirt Town or of the Mod Loader.
