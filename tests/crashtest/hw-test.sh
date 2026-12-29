#!/bin/bash
# hw-test.sh <menu.prx> <crashtest EBOOT.PBP> [mode=s] [linkcrash=keep|0]: one crash run under tools/psp/lockrun (PSP on USB, PSPURP
# launcher in developer mode). Backs up the card's menu plugin (and link.ini), installs the test menu + crash test (mode.txt =
# fault kind, see main.c), starts it, screenshots it 10 s in (psplink-host/shots/crash-<mode>-<t>.png), waits for the launcher,
# prints crash.log / menu.log / crashtest.log / link.log / launcher.log evidence (copies in run/crashlogs/<t>/), then restores the plugin and
# link.ini. linkcrash=0: pspurp-link's own crash handler off for this run (link.ini crash=0), so the menu's hook is first.
# LINKPRX=<pspurp_link.prx> / LAUNCHER=<EBOOT.PBP> env: install that link / launcher build for the run too (restored after).
set -u; H=${PSPHOST:-$HOME/psplink-host}; M=$1; E=$2; MODE=${3:-s}; LC=${4:-keep}
ROOT=$("$H/devhost.sh" | sed -n 's/^HOST0=//p'); [ -n "$ROOT" ] || { echo "no host0 root"; exit 2; }
P="$H/pspcmd.sh"; T=$(date +%H%M%S); L="$ROOT/crashlogs/$T"; mkdir -p "$L"
pull() { "$P" "cp $1 host0:/crashlogs/$T/$2" >/dev/null 2>&1; }
"$P" "ls ms0:/" >/dev/null 2>&1 || { echo "no PSPLink shell (launcher not in developer mode?)"; exit 2; }
pull ms0:/SEPLUGINS/pspurp_menu.prx menu-orig.prx; [ -s "$L/menu-orig.prx" ] || { echo "menu plugin backup failed"; exit 2; }
restore() {
  "$H/card-install.sh" "$L/menu-orig.prx" ms0:/SEPLUGINS/pspurp_menu.prx | tr '\r' '\n' | grep -F 'pspurp_menu.prx' | head -1
  [ -s "$L/link-orig.ini" ] && "$H/card-install.sh" "$L/link-orig.ini" ms0:/PSP/GAME/PSPURPLINK/link.ini | tr '\r' '\n' | grep -F 'link.ini' | head -1
  [ -s "$L/link-orig.prx" ] && "$H/card-install.sh" "$L/link-orig.prx" ms0:/PSP/GAME/PSPURPLINK/pspurp_link.prx | tr '\r' '\n' | grep -F 'pspurp_link.prx' | head -1
  if [ -s "$L/launcher-orig.pbp" ]; then
    "$H/card-install.sh" "$L/launcher-orig.pbp" ms0:/PSP/GAME/PSPURP/EBOOT.PBP | tr '\r' '\n' | grep -F ' EBOOT.PBP' | head -1
    "$H/restart-launcher.sh" --force | tail -1   # the card's own launcher runs again
  fi
}
if [ -n "${LAUNCHER:-}" ]; then   # LAUNCHER=<EBOOT.PBP>: a test launcher build for this run (restored after)
  pull ms0:/PSP/GAME/PSPURP/EBOOT.PBP launcher-orig.pbp; [ -s "$L/launcher-orig.pbp" ] || { echo "launcher backup failed"; exit 2; }
  "$H/card-install.sh" "$LAUNCHER" ms0:/PSP/GAME/PSPURP/EBOOT.PBP >/dev/null || { echo "launcher install failed"; restore; exit 1; }
fi
if [ -n "${LINKPRX:-}" ]; then   # LINKPRX=<pspurp_link.prx>: a test link build for this run (restored after)
  pull ms0:/PSP/GAME/PSPURPLINK/pspurp_link.prx link-orig.prx; [ -s "$L/link-orig.prx" ] || { echo "link prx backup failed"; exit 2; }
  "$H/card-install.sh" "$LINKPRX" ms0:/PSP/GAME/PSPURPLINK/pspurp_link.prx >/dev/null || { echo "link prx install failed"; restore; exit 1; }
fi
if [ "$LC" = 0 ]; then
  pull ms0:/PSP/GAME/PSPURPLINK/link.ini link-orig.ini; [ -s "$L/link-orig.ini" ] || { echo "link.ini backup failed"; exit 2; }
  sed 's/^crash=.*/crash=0/' "$L/link-orig.ini" > "$L/link-test.ini"
  "$H/card-install.sh" "$L/link-test.ini" ms0:/PSP/GAME/PSPURPLINK/link.ini >/dev/null || { echo "link.ini install failed"; restore; exit 1; }
fi
"$H/card-install.sh" "$M" ms0:/SEPLUGINS/pspurp_menu.prx >/dev/null || { echo "menu install failed"; restore; exit 1; }
"$P" "mkdir ms0:/PSP/GAME/PSPURPCRASH" >/dev/null 2>&1
"$H/card-install.sh" "$E" ms0:/PSP/GAME/PSPURPCRASH/EBOOT.PBP >/dev/null || { echo "EBOOT install failed"; restore; exit 1; }
printf '%s' "$MODE" > "$L/mode.txt"; "$H/card-install.sh" "$L/mode.txt" ms0:/PSP/GAME/PSPURPCRASH/mode.txt >/dev/null
"$P" "rm ms0:/PSP/GAME/PSPURPCRASH/crashtest.log" "rm ms0:/PSP/PSPURP/crash.log" >/dev/null 2>&1
echo "start mode=$MODE linkcrash=$LC at $(date +%T)"
cp "$H/pspurp_boot.prx" "$ROOT/pspurp_boot.prx"
"$P" "ldstart host0:/pspurp_boot.prx ms0:/PSP/GAME/PSPURPCRASH/EBOOT.PBP" | grep -v '^HOST0='
sleep 12
"$H/shotf.sh" "$H/shots/crash-$MODE-$T.png" 2>&1 | tail -1
back=0; for i in $(seq 30); do "$P" modlist 2>/dev/null | grep -q PSPURPLauncher && { back=1; break; }; sleep 2; done
echo "launcher back: $back ($(date +%T))"
[ $back = 1 ] || "$H/restart-launcher.sh" --force | tail -1   # the logs and the restore need the launcher
sleep 3
pull ms0:/PSP/PSPURP/menu.log menu.log; pull ms0:/PSP/PSPURP/menu.prev.log menu.prev.log; pull ms0:/PSP/PSPURP/menu.prev2.log menu.prev2.log
pull ms0:/PSP/GAME/PSPURPCRASH/crashtest.log crashtest.log; pull ms0:/PSP/GAME/PSPURPLINK/link.log link.log
pull ms0:/PSP/GAME/PSPURP/launcher.log launcher.log; pull ms0:/PSP/PSPURP/crash.log crash.log
echo "-- crashtest.log"; cat "$L/crashtest.log" 2>/dev/null
echo "-- crash.log (menu)"; cat "$L/crash.log" 2>/dev/null
echo "-- menu.log crash lines"; grep -h -E "crash: " "$L"/menu*.log 2>/dev/null | tail -4
echo "-- link crash lines"; grep -E "crash #|crash: (no|handed)|Exception|EPC" "$L/link.log" 2>/dev/null | tail -5
echo "-- launcher return"; grep -E "return=|crash: " "$L/launcher.log" 2>/dev/null | tail -3
restore
echo "logs: $L"
{ grep -q "crash: -> launcher" "$L/crash.log" 2>/dev/null || grep -q " crash: " "$L/launcher.log"; } &&
  [ "$(grep -o 'return=[a-z]*$' "$L/launcher.log" | tail -1)" = return=crash ] &&
  [ $back = 1 ] && echo PASS || { echo FAIL; exit 1; }
