<p align="center"><a href="https://github.com/cosh03/pspurp"><img src="https://raw.githubusercontent.com/cosh03/pspurp/main/assets/brand/pspurp-logo-horizontal-2x.png" width="568" alt="PSPURP – PSP Ultimate Revival Project"></a></p>

# PSPURP – HOME Menu Plugin (PRO / ARK CFW)

**An in-game HOME menu for custom firmware PSPs: volume, brightness, sleep, screen mode and "Back to PSPURP" in
every game. A PRO / ARK-4 / ARK-5 game plugin (kernel PRX) for PSP homebrew and retail games.**

Website: https://pspurp.quire-studio.com · App: [cosh03/pspurp](https://github.com/cosh03/pspurp)

## What it is

A PRO / ARK-4 **game plugin** (kernel PRX, `pspurp_menu.prx`). In every game, HOME opens the PSPURP menu instead of
the system "Quit the game?" dialog. The XMB/VSH never loads it.

The panel header has "PSPURP" with the game and engine under it (e.g. "The Cabin · AGS"), and the clock with the battery under it (%, charging / on AC / time left). Clock, battery, charger and volume refresh live every 250 ms while the menu is open. The panel is redrawn only when something changes.

- **The game name.** For our players it is the `title` and `system` from the running game's `pspurp.json`. The game folder comes from the launcher's `state.txt` (`last=`), and a player is recognised by its module name. For any other game it is PARAM.SFO `TITLE`, from the EBOOT or from `disc0:`, shown as "PSP game".

Its items:

| Item | What it does |
|---|---|
| Resume | Closes the menu. HOME or Circle do the same. |
| Volume | 0 to 30, the system scale: `sceImposeSetParam(PSP_IMPOSE_MAIN_VOLUME)`, the same setting the volume buttons change. Read when the menu opens. Left/Right = 1 step, L/R = 5 steps. "(muted)" when muted. |
| Brightness | Left/Right = 1 step, L/R = 10 steps, applied live with `sceDisplaySetBrightness`, from a per-model floor to a ceiling of 84, the highest stock level. 100 turns the E1000 backlight off (measured). The floor is 24 on the PSP Street E1000, where 23 or less turns the backlight fully off (measured). Every other model gets 30 until it is measured. A saved value below the floor is raised to the floor.
  The plugin follows the system's own brightness changes every 20 ms while a game runs:
  - **Idle dim:** a lower level with the impose step unchanged. The plugin dims relative to the user's level instead: 2/3 of it, never above the system's dim level, never below the floor.
  - **Restore:** the system's stock level again, on activity or when the backlight comes back. The user's level is set again at once.
  - **Screen button:** a step change within 1.5 s of the screen button. That level is adopted and saved.
  - **0, backlight off:** left alone.

  The first 40 changes go to menu.log as `brightness: display ...`. Saved to `<dev>:/PSP/PSPURP/menu.cfg` (`brightness=NN`) and re-applied at game start, after sleep, and 2 s after anything else sets its own level. |
| Screen mode: <name> | Only in our AGS player. The plugin detects it by its EBOOT path, or under PSPLink by its module name "PSPURP AGS". Cross lets the game run under the overlay for about 1 s while it sends the Select+L chord (see below). The game is then paused again, and the panel shows the new mode read from `<game>/screen.cfg` and the new picture behind it. The game folder comes from the launcher's `state.txt` (`last=`). The footer tip reads "Select + L switches this during play". |
| Controls | Only in our players. An editor (`pspurp_ctl_edit.c`, shared with the launcher) on a pixel PSP map: the d-pad picks a button (the selected one is framed, its action shown below the map), Cross opens the list of actions for this engine from `ms0:/PSP/PSPURP/controls/actions-<engine>.txt` (written by the app; missing: the actions the engine's presets use) with "Nothing" first and the keys from `games/<id>/controls-seen.txt` that no button sends next ("Game also uses: C, Shift"); picking one replaces the button's value. Rows: Stick mode (Left/Right/Cross: dpad, mouse, analog, off), Preset (Left/Right choose among the built-in and card `presets.cfg` presets of this engine, Cross uses it), Save as new preset (`[user-psp-<n>]` "My preset <n>" appended to `presets.cfg`), Reset to Auto (`games/<id>/controls-auto.cfg`) or to default (the engine's default preset); buttons `controls.cfg` leaves empty show and count `games/<id>/controls-base.cfg` (Godot: the game's own map; GameMaker: its controls.txt or the player's own keys), System shortcuts (read-only list). Circle back. Everything is read before pausing into the overlay allocation (`CtlEdit`, ~40 KB after the panel scratch); changes stay in memory and are written once per file after the game runs again (`finish`: `presets.cfg` if a preset was saved, `controls.cfg`, RetroArch `.rmp` files listed in `games/<id>/controls-rmp.txt`, byte-identical to the app's), then `pspurp_controls_signal()` (menu.log: "controls: wrote ...", "signalled N player(s)"). Not written when the system is suspending. Shared parser `pspurp_controls.c` (canonical copy in pspurp-launcher, `PCTL_FILE_MAX=8192` here). |
| Back to PSPURP | With one of our players running (Ren'Py, LÖVE, PICO-8, TIC-80, Bitsy, AGS) the game is asked to quit itself first: L + R + Start is held through the button intercept for up to 4 s, and the player takes its own way back (saves, audio and Media Engine decoders stopped, then its LoadExec of the launcher). Only if the game is still running after that (or for EasyRPG / RetroArch / other games) the menu chain-loads `<home>/EBOOT.PBP` (see Install folder below) with argv `[launcher, "pspurp-return=menu"]`, apitype MS2 (EF2 on ef0:), through `sctrlKernelLoadExecVSHWithApitype`, falling back to `sceKernelLoadExecVSHMs2`. Without a launcher the item reads "Quit to XMB" (`sceKernelExitVSHVSH`). |
| Sleep | First the menu closes, the frame is restored, the game threads resume and input is unmasked. After 0.5 s, `scePowerRequestSuspend`. From the suspend request, or the callback's suspending or power-switch flag, until 1 s after resume, the plugin does no I/O at all: no Memory Stick log or config writes and no tty output. A log write racing the suspend left the PSP blinking green and never asleep. The power callback (the main thread waits with `*CB`) only sets flags and returns at once. It closes an open menu when the system starts suspending and re-applies the brightness on resume. Sleep can't be tested under PSPLink: its USB session can block a resume. |
| System menu | Closes our menu completely: frame restored, game running, input unmasked. Then the system popup goes on and one synthetic HOME press opens the Sony dialog. The plugin calls `sceImposeHomeButton(1)` first; if nothing shows within 300 ms, it forces HOME on for 50 ms through the button intercept. With `system_trigger=0` in menu.cfg, the plugin waits up to 5 s for a real HOME press instead. |

Holding HOME for 1 s does the same without opening our menu. Every handover step is logged with the display layers, the button intercept and the popup state.

If no sign of the dialog appears within 1 s of that press, HOME is ours again. Signs of the dialog are impose masking the game's buttons, or a display layer changing. Otherwise HOME comes back after Circle, Cross or HOME, or after 60 s. No game thread is ever paused during a handover.

### Game exits and crashes go back to PSPURP

- **Exits.** `sceKernelExitGame` / `sceKernelExitGameWithStatus` are patched (systemctrl `sctrlHENPatchSyscall`) in games when a PSPURP launcher is on the card: a player's error screen, libc `exit()` or a failed chain-load LoadExecs the launcher (argv `pspurp-return=exit`). The system HOME dialog's Quit still goes to the XMB.
- **Crashes.** `module_start` registers a default CPU exception handler (PSPLink's `exception_asm.S`, as in pspurp-link) before the game starts. Handlers registered later come first: a player's own (AGS `exception.prx` logs to `lastrun.log`, then returns itself), pspurp-link with `crash=1` (developer mode), PSPLink. Unhandled crashes used to freeze the PSP until the power switch, and then it was back at the XMB. Now the faulting thread is halted and a kernel thread of ours LoadExecs the launcher with `pspurp-return=crash` and `pspurp-crash=<cause, thread, handler; epc / ra as module + offset, badvaddr, sp>`, which the launcher writes to `launcher.log`. The same lines go to `menu.log` and to `PSP/PSPURP/crash.log`, which is appended to and never rotated. A game that holds nearly all user memory is under the card-write floor (`cardio.c`), so those two files can stay empty, and then `launcher.log` is the record. In the launcher itself, without a launcher or with an exit already under way, the thread is only halted, and HOME still works.
- **Crashes caught by pspurp-link.** In developer mode pspurp-link (`crash=1`) is first in the chain. It reports the crash (shell, `link.log`, `host0:/crash/`), then hands it on through our export `PspurpCrash`/`pspurpCrashReturn` (NID 0x39739F30, found with `sctrlHENFindFunction`), so the PSP goes back to the launcher in both modes. In user mode the link has no handler (`user_crash=0`) and ours is first.
- **Hardware test.** `tests/crashtest` builds an EBOOT that faults 6 s after start. `mode.txt` in its folder picks the fault: `s` store to 0, `l` load from 0, `k` store to kernel memory, `j` jump to 0, `b` break. Run `tests/crashtest/hw-test.sh <pspurp_menu.prx> <EBOOT.PBP> [mode] [keep|0]` under the PSP lock, with the launcher in developer mode. `0` turns pspurp-link's handler off for the run. `LINKPRX=` / `LAUNCHER=` install test link / launcher builds. It takes a screenshot 10 s in, expects `return=crash` plus a crash record, and restores everything it changed. PPSSPP doesn't load the plugin, so it can't run this test.

## Part of PSPURP

PSPURP (PSP Ultimate Revival Project) turns a custom-firmware PSP into a home for indie and retro games: the
desktop app imports games, converts them for the PSP and syncs them to the Memory Stick; the PSP side is a cover
launcher plus one player per engine. Website: **https://pspurp.quire-studio.com**

| Component | Repo |
|---|---|
| Desktop app (Windows/Linux) | [cosh03/pspurp](https://github.com/cosh03/pspurp) |
| PSP cover launcher | [cosh03/pspurp-launcher](https://github.com/cosh03/pspurp-launcher) |
| HOME-menu plugin (PRO/ARK) | [cosh03/pspurp-menu](https://github.com/cosh03/pspurp-menu) |
| RPG Maker 2000/2003 (EasyRPG Player fork) | [cosh03/pspurp-easyrpg, branch psp-pspurp](https://github.com/cosh03/pspurp-easyrpg/tree/psp-pspurp) |
| PICO-8 (FAKE-08 fork) | [cosh03/pspurp-pico8, branch psp](https://github.com/cosh03/pspurp-pico8/tree/psp) |
| TIC-80 | [cosh03/pspurp-tic80](https://github.com/cosh03/pspurp-tic80) |
| LÖVE (love2d) | [cosh03/pspurp-love](https://github.com/cosh03/pspurp-love) |
| Bitsy | [cosh03/pspurp-bitsy](https://github.com/cosh03/pspurp-bitsy) |
| Adventure Game Studio (AGS fork) | [cosh03/pspurp-ags, branch psp](https://github.com/cosh03/pspurp-ags/tree/psp) |
| GBA/GB/GBC/NES via RetroArch | [cosh03/pspurp-retro](https://github.com/cosh03/pspurp-retro) |
| PSPLink fork (USB debugging) | [cosh03/pspurp-psplink, branch pspurp](https://github.com/cosh03/pspurp-psplink/tree/pspurp) |
| Community backend | [cosh03/pspurp-community](https://github.com/cosh03/pspurp-community) |

Most people never build this repo themselves: the [PSPURP app](https://github.com/cosh03/pspurp/releases) ships a
tested binary and installs it on the Memory Stick.

## Status and compatibility

- **Real hardware:** developed and used on a PSP Street E1000 with PRO CFW (Infinity); menu, volume, brightness,
  sleep, Back to PSPURP and the System-menu handover are hardware-tested there. Other models get a safe default
  brightness floor until measured. ARK-4/5 install lines are documented but less tested than PRO.
- **PPSSPP** cannot load kernel plugins inside games, so testing is host renders + real hardware (PSPLink).
- If any kernel import it needs is missing, the plugin leaves HOME to the system: worst case you get the normal
  "Quit the game?" dialog.

## In the XMB

The same PRX is also listed for the VSH: PRO `vsh.txt`, or the ARK `vsh,` line. There it only re-applies the saved brightness at startup and after sleep, and answers the idle dim the same way as in games.

It has no menu, does not touch HOME and writes nothing. It reads menu.cfg once. If anything it needs is missing, its thread just ends.

## How it works

- **Game mode only.** `module_start` returns without starting anything unless `sceKernelInitKeyConfig() == GAME`.
- **HOME.** `sceImposeSetHomePopup(0)` turns the system dialog off. It is re-asserted every second in case a game turns it back on. A kernel thread polls `sceCtrlPeekBufferPositive` every 20 ms; kernel reads can see HOME.
- **Handing HOME back to the system.** The popup goes back on, and our thread steps aside until the dialog has been dealt with: Circle, Cross, a second HOME press, or 60 s. Then the popup goes off again.
- **Pause.** Every running user-mode thread (attr USER) is suspended, except threads named psplink*. Threads the game had already suspended are left as they are. All 16 user buttons are masked with `sceCtrlSetButtonIntercept(0xFFFF, IGNORE)`.
  - On close the mask stays until every button is released, so the Cross that chose "Resume" never reaches the game. Then the threads are resumed.
  - No file I/O happens while the game is paused, because a suspended thread may hold the Memory Stick lock.
  - No power, impose or RTC calls happen while the game is paused either, because a suspended game thread may hold those locks too. Battery and volume are read just before pausing, and the clock advances from the system timer.
  - **Watchdog.** A second kernel thread watches the menu thread. If the menu thread stops ticking for 3 s while the game is paused (it is blocked on a lock), the watchdog resumes the game, removes the overlay and hands HOME back to the system until the next game start.
- **Drawing.**
  - The displayed frame is read via `sceDisplayGetFrameBuf`, in any of the four formats (565 / 5551 / 4444 / 8888, any stride).
  - It is copied and darkened into our own 512x272 RGB565 buffer (272 KB, from partition 1, else 2). The panel is drawn on that copy with an 8x8 font (the PSPSDK debug font).
  - The copy is shown with `sceDisplaySetFrameBufferInternal(0, ...)`, display priority 0, above the game. Every 30 frames the plugin checks that priority 0 still shows our buffer; if not, it logs that and sets it again.
  - The panel is drawn off-screen into its own buffer, then copied onto the overlay in one pass, and only when something on it changed. Drawing straight onto the shown buffer let the display catch a half-drawn panel, which made it flicker; the first hardware test showed this.
  - On close, priority 0 is cleared and the game's own framebuffer shows again. It was never written to, so the screen is restored exactly. This also works with no game frame at all (PSPLink): the background is just dark.
- **Failure means HOME goes to the system.** At start, every import HOME handling needs is checked. A kernel stub the loader linked is a `j` instruction; if a stub is not linked, the plugin never touches HOME and logs it. If the overlay memory or the display call fails, the popup goes back on and the next HOME press reaches the system dialog.
- **Log.** `<dev>:/PSP/PSPURP/menu.log` is rewritten at every game start; the run before is kept as `menu.prev.log` (so the in-game log survives the launcher boot after a return or a freeze). Every state transition is logged there, written once the game is running again, with time stamps in tenths of a second. The same lines go live to PSPLink's shell through `Kprintf`.
- **Storage (`<dev>`).** The game's own device (ms0:/ef0:), else the device that has the launcher (`<home>/EBOOT.PBP`), else the one that has `PSP/`. This covers the PSP Go's ef0:.
- **Install folder (`<home>`).** PSPURP may sit in an XMB category folder (`PSP/GAME/CAT_<name>/PSPURP`, Game Categories Lite / ARK). `<home>` = the one line in `<dev>:/PSP/PSPURP/home.txt` (written by the launcher at start and by the PC app after a move; contract in pspurp-launcher DESIGN.md §1, shared parser `src/pspurp_home.h`); missing, unparsable or not under `<dev>:/PSP/GAME/` = `<dev>:/PSP/GAME/PSPURP`. Read once at game start: return to the launcher, launcher / AGS (`<home>/players/ags/`) / LÖVE (`<home>/players/love`) detection by boot path, `state.txt`, `games/<id>` (busy= for the link), `dev.txt`, `device.json`. menu.log shows it (`home ... (home.txt|default)`).

### Screen mode: chord injection, not a shared flag

The AGS player already cycles screen modes on Select+L (`Engine/platform/psp/psp_input.cpp`). The plugin presses that chord for it with `sceCtrlSetButtonIntercept(..., SCE_CTRL_MASK_APPLY_BUTTONS)`: Select, then L, then release, 250 ms per step so 4 fps games still see every step.

A shared-memory flag would need new code and a new build of every player, plus an exported plugin API they import weakly. The chord needs no player change, and if the plugin is missing nothing breaks. Other players have no Select+L chord, so the item only shows in the AGS player.

## Build and test

Requirements: the [pspdev toolchain](https://github.com/pspdev/pspdev) and Python 3.

- `./build.sh` builds `pspurp_menu.prx` and `pspurp_menu_selftest.prx` with the pspdev toolchain. `./sync.sh` is the maintainer's wrapper that builds on a separate Linux build host and fetches the PRX files + `out/` renders.
- `tests/run.sh` runs on any Linux box with gcc: a native gcc + ASan/UBSan build of `ui.c`. It checks every pixel format, the item order and config parsing, and writes PNG renders to `out/`.
- `pspurp_menu_selftest.prx` is the same plugin built with `-DMENU_SELFTEST`. It opens the menu by itself three times, at 12 s, 22 s and 32 s after start. The first time it does a brightness round trip (-20, read back, restore). Each time it moves to the Brightness row and resumes after 5 s.
- **Hardware test over PSPLink.** Use `ldstart host0:/pspurp_menu_selftest.prx` from pspsh after a `reset`, then run a game with `NORESET=1 run-ags.sh`. Afterwards, `cp ms0:/PSP/PSPURP/menu.log host0:/menu.log`.
- **PPSSPP** can't run kernel plugins inside games: it has no PRO/ARK plugin loading, and none of the `*_driver` / `SystemCtrlForKernel` imports.

### PSPLink notes

- PSPLink is itself the running "game". `sceKernelInitFileName()` is empty under it, so there's no Screen mode, and "Back to PSPURP" ends the PSPLink session.
- PSPLink's own threads are kernel threads and are not paused. A game started with `ld` is paused like any other.
- `reset` in PSPLink unloads the plugin. A plugin installed in game.txt loads again only when a game is started from the XMB.

## Developer mode ("PC control")

With `<home>/dev.txt` on the card the plugin loads PSPLink (`PSP/GAME/PSPLINK/psplink.prx`,
argv[0] = PSPLink's EBOOT, start dir host0:/) in every game except the launcher (which loads its own) and
PSPLink itself, unless a module named PSPLINK is already there. It also runs the shared remote-input poller
(`src/pspurp_remote.c`, canonical copy in pspurp-launcher): `press.sh home` on the PC opens this menu,
other buttons navigate it. No dev.txt: nothing of this runs (one stat at start).

Timed return (any mode, for PC test runs where nobody quits the game, e.g. smoke runs over the WiFi link, which
stops while a game runs): `<root>/PSP/PSPURP/return-after.txt` with `secs=N` (5..3600; psplink-host
`launch.sh --back N` writes it right before a remote launch) makes the next game go back to the launcher after
N s the "Back to PSPURP" way (`pspurp-return=timed`; our players quit themselves). Read and deleted at the game's
start; a file older than 5 min (FAT mtime vs the PSP's local clock: a launch that never happened) is ignored.

## Install (the PSPURP PC app does this at sync)

- PRO: `ms0:/SEPLUGINS/pspurp_menu.prx` plus the line `ms0:/SEPLUGINS/pspurp_menu.prx 1` in `SEPLUGINS/game.txt`.
- ARK-4: the line `game, ms0:/SEPLUGINS/pspurp_menu.prx, on` in `SEPLUGINS/PLUGINS.TXT`.

## Based on / credits

- [pspdev / PSPSDK](https://github.com/pspdev/pspsdk) – toolchain and SDK (BSD). The 8x8 font is the PSPSDK
  debug font (BSD).
- Custom firmware plugin interfaces: PRO CFW and [ARK-4/5](https://github.com/PSP-Archive/ARK-4)
  (`SystemCtrlForKernel`, `sctrlKernelLoadExecVSHWithApitype`).
- Developer mode loads [PSPLink](https://github.com/cosh03/pspurp-psplink/tree/pspurp) (fork of
  [pspdev/psplinkusb](https://github.com/pspdev/psplinkusb), BSD).
- Colours from the shared PSPURP theme (`src/theme.h`, generated by the app repo's theme tool).

## License

MIT – see [LICENSE](LICENSE). Copyright (c) 2026 PSPURP contributors.
