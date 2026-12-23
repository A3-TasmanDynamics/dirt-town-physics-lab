# Physics Lab: changelog

## 0.6.0-beta.2 (23 December 2026)

- New: the diff lock is a real lock. It joins the truck's rear drive wheels so that none can spin on its own, like a tandem-drive truck's diff locks. A 6x6's front diff stays open, so it still steers. It goes in at 40 km/h or less with no wheels spinning and the throttle eased, stays in until the driveline has unwound, and drops out over 40. Before, the key only tightened the game's limited slip, which moves torque but lets the wheels turn at different speeds.
- Fixed: the diff lock key often did nothing, because Physics Lab couldn't find the truck's drive settings. It no longer needs them.
- Fixed: a newly delivered truck could start with the diff lock already on, left over from a truck you had removed.
- Changed: the lock works only on the truck you're in. Before, it changed every truck of that item.

## 0.6.0-beta.1 (23 December 2026): first beta

For Dirt Town 0.2.0 build 8bc760ee0dcf (the public update of 21 December 2026). One file, `XInput1_4.dll`, next to `dirttown.exe`: no Mod Loader needed.

- The panel for whatever machine you drive, drawn with the game's own Dear ImGui: Loads, Motion, Wheels and Bodies pages. It starts hidden; the panel key (Insert) shows it, turns its pages and hides it again.
- Tare (Home), and CSV recording (End) into `physics_lab_telemetry` next to the game.
- The diff lock for vehicle mods. Physics Lab reads the item of the truck you drive from its own file, and if it has a `diff_lock` toggle it works that toggle's key itself (K on the Volvo FMX), setting the drive's `limited_slip` to 1.05 and back. A slip at the top of the screen says when it switches; the panel shows its state. Not reliable in this version: it doesn't always find the truck's drive settings.
- Settings in `physics_lab.ini` and a log in `physics_lab.log`, both next to the game. The log names files by their folder only, never by a full path, so it's safe to post.
