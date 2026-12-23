# Physics Lab: changelog

## 0.6.0-beta.1 (23 December 2026): first beta

For Dirt Town 0.2.0 build 8bc760ee0dcf (the public update of 21 December 2026). One file, `XInput1_4.dll`, next to `dirttown.exe`: no Mod Loader needed.

- The panel for whatever machine you drive, drawn with the game's own Dear ImGui: Loads, Motion, Wheels and Bodies pages. It starts hidden; the panel key (Insert) shows it, turns its pages and hides it again.
- Tare (Home), and CSV recording (End) into `physics_lab_telemetry` next to the game.
- The diff lock for vehicle mods. Physics Lab reads the item of the truck you drive from its own file, and if it has a `diff_lock` toggle it works that toggle's key itself (K on the Volvo FMX), setting the drive's `limited_slip` to 1.05 and back. A slip at the top of the screen says when it switches; the panel shows its state. Not reliable yet: it doesn't always find the truck's drive setting.
- Settings in `physics_lab.ini` and a log in `physics_lab.log`, both next to the game. The log names files by their folder only, never by a full path, so it's safe to post.
