#!/usr/bin/env bash
# Provision a BLANK Sunny microSD from the canonical repo assets.
#
# Deliberately needs NO existing Sunny SD card: the microSD cards are
# DEPLOYMENT TARGETS, not masters. If both cards vanish, this script plus the
# repo must be enough to make a new one.
#
#   usage: scripts/provision_sunny_sd.sh /media/you/SUNNYSD
#
# Never formats. Never partitions. Never writes outside <mountpoint>/sunny.
set -euo pipefail

CANON="$(cd "$(dirname "${BASH_SOURCE[0]}")/../assets/sdcard/sunny" && pwd)"
DEST="${1:-}"

die() { echo "ERROR: $*" >&2; exit 1; }

[ -n "$DEST" ] || die "no destination given. usage: $0 <mountpoint>"
[ -d "$DEST" ] || die "destination '$DEST' is not a directory"

# --- refuse anything that looks like a system location -------------------
case "$(readlink -f "$DEST")" in
  /|/boot|/boot/*|/etc|/etc/*|/usr|/usr/*|/var|/var/*|/home|/root|/bin|/sbin|/lib|/lib/*|/opt|/srv)
    die "refusing to write to system path '$DEST'" ;;
esac
[ "$(readlink -f "$DEST")" = "$(readlink -f "$HOME")" ] && die "refusing to write to \$HOME"

# --- require a removable device, or explicit confirmation ----------------
SRC_DEV="$(findmnt -no SOURCE --target "$DEST" 2>/dev/null || true)"
BASE="$(lsblk -no PKNAME "$SRC_DEV" 2>/dev/null || true)"
RM="$(cat "/sys/block/${BASE:-none}/removable" 2>/dev/null || echo 0)"
if [ "$RM" != "1" ]; then
  echo "WARNING: '$DEST' ($SRC_DEV) is NOT on a removable device."
  read -r -p "Type PROVISION to continue: " ok
  [ "$ok" = "PROVISION" ] || die "aborted"
fi

echo "canonical source : $CANON"
echo "destination      : $DEST  (device $SRC_DEV, removable=$RM)"

# --- expected inventory ---------------------------------------------------
declare -A EXPECT=( [animations/headbang]=27 [animations/gyrate]=40 \
                    [animations/rage]=24 [animations/rail_rider]=43 \
                    [ui/stage_power]=55 )
WAV_REL="audio/songs/Sunny_Bench_Test.wav"
WAV_SIZE=2880044
WAV_MD5=c842379fa3342fa1c9b1c513cb8ceb18

# --- verify the SOURCE before touching the card --------------------------
for rel in "${!EXPECT[@]}"; do
  n=$(ls -1 "$CANON/$rel"/*.bin 2>/dev/null | wc -l)
  [ "$n" -eq "${EXPECT[$rel]}" ] || die "canonical $rel has $n files, expected ${EXPECT[$rel]}"
done
[ -f "$CANON/$WAV_REL" ] || die "canonical WAV missing"
[ "$(stat -c%s "$CANON/$WAV_REL")" -eq "$WAV_SIZE" ] || die "canonical WAV wrong size"
[ "$(md5sum "$CANON/$WAV_REL" | cut -d' ' -f1)" = "$WAV_MD5" ] || die "canonical WAV hash mismatch"
echo "source verified."

# --- copy -----------------------------------------------------------------
mkdir -p "$DEST/sunny"
cp -r "$CANON/." "$DEST/sunny/"
sync

# --- verify the DESTINATION ----------------------------------------------
fail=0
for rel in "${!EXPECT[@]}"; do
  n=$(ls -1 "$DEST/sunny/$rel"/*.bin 2>/dev/null | wc -l)
  if [ "$n" -eq "${EXPECT[$rel]}" ]; then printf '  OK   %-24s %s\n' "$rel" "$n"
  else printf '  FAIL %-24s %s (expected %s)\n' "$rel" "$n" "${EXPECT[$rel]}"; fail=1; fi
done
dsz=$(stat -c%s "$DEST/sunny/$WAV_REL" 2>/dev/null || echo 0)
dmd5=$(md5sum "$DEST/sunny/$WAV_REL" 2>/dev/null | cut -d' ' -f1 || echo none)
if [ "$dsz" = "$WAV_SIZE" ] && [ "$dmd5" = "$WAV_MD5" ]; then printf '  OK   %-24s %s bytes, md5 verified\n' "$WAV_REL" "$dsz"
else printf '  FAIL %-24s size=%s md5=%s\n' "$WAV_REL" "$dsz" "$dmd5"; fail=1; fi

sync
[ "$fail" -eq 0 ] || die "verification FAILED -- do not use this card"
echo "provisioning complete. Unmount before removing the card."
