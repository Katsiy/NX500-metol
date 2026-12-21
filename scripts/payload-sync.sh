#!/bin/sh
# Publish each file by same-filesystem rename, including running executables.
# Called by install.sh; never deletes files absent from the source tree.
#
# Performance (2026-12-21):
#   - On a fresh/empty destination: single tar stream + single batch cksum verify.
#   - On an existing destination: 2-process batch cksum diff skips identical files
#     (zero flash writes / zero forks for unchanged files), then atomically stages
#     and renames only new or modified entries.
set -eu
[ "$#" = 2 ] && [ -d "$1" ] || exit 2
SRC=$1
DST=$2

BB=
if [ -x /mnt/mmc/scripts/busybox ]; then
    BB=/mnt/mmc/scripts/busybox
elif [ -x /opt/usr/nx-ks/busybox ]; then
    BB=/opt/usr/nx-ks/busybox
fi

has_cmd() { command -v "$1" >/dev/null 2>&1; }

# Prefer native GNU coreutils/findutils on Tizen (6-7x faster than BusyBox on ARMv7);
# fall back to bundled BusyBox if any utility is absent from PATH.
run_cmp()  { if has_cmd cmp;  then cmp "$@";  elif [ -n "$BB" ]; then "$BB" cmp "$@";  else return 127; fi; }
run_find() { if has_cmd find; then find "$@"; elif [ -n "$BB" ]; then "$BB" find "$@"; else return 127; fi; }
run_awk()  { if has_cmd awk;  then awk "$@";  elif [ -n "$BB" ]; then "$BB" awk "$@";  else return 127; fi; }
run_tar()  { if has_cmd tar;  then tar "$@";  elif [ -n "$BB" ]; then "$BB" tar "$@";  else return 127; fi; }
run_sort() { if has_cmd sort; then sort "$@"; elif [ -n "$BB" ]; then "$BB" sort "$@"; else return 127; fi; }

cksum_tree() {
    if has_cmd find && has_cmd cksum; then
        (cd "$1" && find . -type f -exec cksum {} +)
    elif [ -n "$BB" ]; then
        (cd "$1" && "$BB" find . -type f -exec "$BB" cksum {} +)
    else
        (cd "$1" && find . -type f -exec cksum {} +)
    fi
}

is_empty_dir() {
    for _e in "$1"/* "$1"/.[!.]* "$1"/..?*; do
        [ -e "$_e" ] || [ -L "$_e" ] && return 1
    done
    return 0
}

publish_one() {
    source=$1
    target=$2
    parent=${target%/*}
    [ -d "$parent" ] || mkdir -p "$parent" || return 1
    temp=$target.nx-sync.$$
    cp -a "$source" "$temp" || { rm -f "$temp"; return 1; }
    if [ -L "$source" ]; then
        [ "$(readlink "$source")" = "$(readlink "$temp")" ] || { rm -f "$temp"; return 1; }
    else
        run_cmp -s "$source" "$temp" || { rm -f "$temp"; return 1; }
    fi
    mv -f "$temp" "$target" || { rm -f "$temp"; return 1; }
}

mkdir -p "$DST" || exit 1

TMPDIR_SYNC=${TMPDIR:-/tmp}
SRC_SUM="$TMPDIR_SYNC/.nx-sync-src.$$"
DST_SUM="$TMPDIR_SYNC/.nx-sync-dst.$$"
DIFF_LIST="$TMPDIR_SYNC/.nx-sync-diff.$$"
LINK_LIST="$TMPDIR_SYNC/.nx-sync-links.$$"
trap 'rm -f "$SRC_SUM" "$DST_SUM" "$DIFF_LIST" "$LINK_LIST"' EXIT HUP INT TERM

# Fast Path 1: fresh/empty destination (first install — no running executables in $DST)
if is_empty_dir "$DST"; then
    (cd "$SRC" && run_tar cf - .) | (cd "$DST" && run_tar xf -) || exit 1
    cksum_tree "$SRC" | LC_ALL=C run_sort > "$SRC_SUM" || exit 1
    cksum_tree "$DST" | LC_ALL=C run_sort > "$DST_SUM" || exit 1
    run_cmp -s "$SRC_SUM" "$DST_SUM" || exit 1
    exit 0
fi

# Fast Path 2: incremental sync — batch cksum diff, atomic rename only for changed/new files
cksum_tree "$SRC" > "$SRC_SUM" || exit 1
cksum_tree "$DST" > "$DST_SUM" 2>/dev/null || : > "$DST_SUM"

run_awk '
    NR == FNR {
        val = $1 " " $2
        path = $0
        sub(/^[^ ]+ +[^ ]+ +/, "", path)
        dst[path] = val
        next
    }
    {
        val = $1 " " $2
        path = $0
        sub(/^[^ ]+ +[^ ]+ +/, "", path)
        if (!(path in dst) || dst[path] != val) print path
    }
' "$DST_SUM" "$SRC_SUM" > "$DIFF_LIST" || exit 1

while IFS= read -r rel; do
    [ -n "$rel" ] || continue
    rel=${rel#./}
    publish_one "$SRC/$rel" "$DST/$rel" || exit 1
done < "$DIFF_LIST"

# Symlinks (rare on FAT/exFAT, preserved for POSIX trees and unit tests)
(cd "$SRC" && run_find . -type l) > "$LINK_LIST" 2>/dev/null || : > "$LINK_LIST"
while IFS= read -r rel; do
    [ -n "$rel" ] || continue
    rel=${rel#./}
    if [ -L "$DST/$rel" ] && [ "$(readlink "$SRC/$rel")" = "$(readlink "$DST/$rel")" ]; then
        continue
    fi
    publish_one "$SRC/$rel" "$DST/$rel" || exit 1
done < "$LINK_LIST"
