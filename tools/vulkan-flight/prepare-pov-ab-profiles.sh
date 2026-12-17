#!/usr/bin/env bash
set -Eeuo pipefail

SOURCE_DATA=${1:-"$HOME/.kodi"}
DESKTOP_DIR=${XDG_DESKTOP_DIR:-$(xdg-user-dir DESKTOP 2>/dev/null || true)}
DESKTOP_DIR=${DESKTOP_DIR:-"$HOME/Desktop"}
PROFILE_ROOT=${2:-"$DESKTOP_DIR/kodi-pov-ab-profiles"}
ENABLED="$PROFILE_ROOT/pov-enabled"
DISABLED="$PROFILE_ROOT/pov-disabled"

fail() { printf 'Profile preparation failed: %s\n' "$*" >&2; exit 2; }
[[ -d "$SOURCE_DATA/userdata/Database" ]] || fail "source Kodi data directory is unavailable: $SOURCE_DATA"
if pgrep -x kodi.bin >/dev/null 2>&1 || pgrep -x kodi >/dev/null 2>&1; then
  pgrep -a -x kodi.bin || true
  pgrep -a -x kodi || true
  fail "Kodi must be closed before profile copies are made"
fi
[[ ! -e "$ENABLED" && ! -e "$DISABLED" ]] || fail "profile destination already exists; preserve it and choose a new root"

python3 - "$SOURCE_DATA" <<'PY'
import glob, pathlib, sqlite3, sys
dbs = glob.glob(str(pathlib.Path(sys.argv[1]) / "userdata/Database/Addons*.db"))
if not dbs:
    raise SystemExit("no Kodi add-on database found in source profile")
db = max(dbs, key=lambda p: int(pathlib.Path(p).stem.removeprefix("Addons") or 0))
con = sqlite3.connect(f"file:{db}?mode=ro", uri=True)
try:
    row = con.execute("SELECT enabled FROM installed WHERE addonID=?", ("plugin.video.pov",)).fetchone()
finally:
    con.close()
if row is None or row[0] != 1:
    raise SystemExit("source profile does not have plugin.video.pov installed and enabled")
print(f"Source profile verified: {db}; plugin.video.pov enabled=1")
PY

mkdir -p "$PROFILE_ROOT"
cp -a --reflink=always "$SOURCE_DATA" "$ENABLED"
cp -a --reflink=always "$SOURCE_DATA" "$DISABLED"

python3 - "$ENABLED" "$DISABLED" <<'PY'
import glob, pathlib, sqlite3, sys
def latest_db(root):
    dbs = glob.glob(str(pathlib.Path(root) / "userdata/Database/Addons*.db"))
    if not dbs:
        raise SystemExit(f"no add-on database in {root}")
    return max(dbs, key=lambda p: int(pathlib.Path(p).stem.removeprefix("Addons") or 0))
enabled_db, disabled_db = map(latest_db, sys.argv[1:])
con = sqlite3.connect(enabled_db)
try:
    row = con.execute("SELECT enabled FROM installed WHERE addonID=?", ("plugin.video.pov",)).fetchone()
    if row != (1,):
        raise SystemExit("enabled copy differs from source expectation")
finally:
    con.close()
con = sqlite3.connect(disabled_db)
try:
    row = con.execute("SELECT enabled FROM installed WHERE addonID=?", ("plugin.video.pov",)).fetchone()
    if row != (1,):
        raise SystemExit("disabled copy differs from source expectation")
    con.execute("UPDATE installed SET enabled=0, disabledReason=1 WHERE addonID=?",
                ("plugin.video.pov",))
    con.commit()
finally:
    con.close()
con = sqlite3.connect(f"file:{disabled_db}?mode=ro", uri=True)
try:
    row = con.execute("SELECT enabled,disabledReason FROM installed WHERE addonID=?",
                      ("plugin.video.pov",)).fetchone()
finally:
    con.close()
if row != (0, 1):
    raise SystemExit(f"disabled copy verification failed: {row!r}")
print(f"POV-on profile:  {sys.argv[1]} ({enabled_db})")
print(f"POV-off profile: {sys.argv[2]} ({disabled_db}; enabled=0, USER disabledReason=1)")
PY

printf '\nBoth copies use filesystem reflinks; the source profile was not modified.\n'
printf 'Run the installed GL flight helper with KODI_DATA set to one profile root and the matching --pov-enabled/--pov-disabled option.\n'
