#!/bin/sh
# Install only the pinned Log117 closure. Does not activate gamma or rebuild fast start.
set -eu
DST=${GAMMA_DST:-/opt/usr/nx-ks/gamma}
VERSION=${GAMMA_VERSION_FILE:-/etc/version.info}
RUN=${GAMMA_RUN:-/tmp/nx-lut-lite}
APP_FILE=${GAMMA_APP_FILE:-/usr/apps/com.samsung.di-camera-app/bin/di-camera-app}
fail() { printf 'RESULT=%s\n' "$1"; exit 1; }

if command -v sha256sum >/dev/null 2>&1; then
    SHA_CMD=sha256sum
else
    SHA_CMD='/opt/usr/nx-ks/busybox sha256sum'
fi
hash() { $SHA_CMD "$1" | cut -d' ' -f1; }

# ---- 固件变体（2026-12-09 / 2026-12-21 适配 Reframe V1.70）-------------------
# Reframe 重编了 /usr/apps/.../di-camera-app，gamma 引擎第一跳硬校验 app FNV-1a：
#   - 原厂 1.12       : 0x24e04871 (sha256 55dcc781…) → log117
#   - Reframe V1.53/58: 0xeae0725a (sha256 bee80a5f…) → log117-reframe
#   - Reframe V1.70   : 0x336c27bb (sha256 15b73e46…) → log117-reframe-v170
detect_variant() {
    if [ -f /usr/lib/libnx500_native_features.so ] || [ -f /opt/usr/.nx500-pw-lut ]; then
        echo reframe
    else
        echo factory
    fi
}
REFRAME_V170_APP_SHA=15b73e46016582acb8a2e9c9537a453608e0b7443a56436bd5e42f0d62b8db93
detect_reframe_profile() {
    if [ -f "$APP_FILE" ] && [ "$(hash "$APP_FILE")" = "$REFRAME_V170_APP_SHA" ]; then
        echo reframe-v170
    else
        echo reframe
    fi
}

VARIANT=${GAMMA_VARIANT:-$(detect_variant)}
case "$VARIANT" in
factory)
    PROFILE=log117
    DEF_SRC=/mnt/mmc/metol-extensions/log117
    ALT_SRC=/mnt/mmc/metol-extensions/log117-reframe
    PIN=a30ad550a68653d475aee8201e20dfbd16fd91802f2f5a41ea2e49c60fdcbf6f
    ;;
reframe)
    RF_PROF=$(detect_reframe_profile)
    if [ "$RF_PROF" = reframe-v170 ]; then
        PROFILE=log117-reframe-v170
        DEF_SRC=/mnt/mmc/metol-extensions/log117-reframe-v170
        PIN=73839b5fa54252f4b0f44db3ddb1dc581c684181735ae47d148b8f52e4fb6d7c
    else
        PROFILE=log117-reframe
        DEF_SRC=/mnt/mmc/metol-extensions/log117-reframe
        PIN=7dd371e9651def91fc6c7d7f88fee826b6d8fa70bd3f3878e9282db0888b4350
    fi
    ALT_SRC=/mnt/mmc/metol-extensions/log117
    ;;
*) fail USAGE_BAD_VARIANT ;;
esac
SRC=${GAMMA_SRC:-$DEF_SRC}

verify() {
    [ -d "$1" ] && [ ! -L "$1" ] && [ -f "$1/payload.sha256" ] && [ ! -L "$1/payload.sha256" ] || return 1
    [ "$(hash "$1/payload.sha256")" = "$PIN" ] || return 1
    while read -r expected name; do
        [ -n "${expected:-}" ] && [ -n "${name:-}" ] || continue
        [ -f "$1/$name" ] && [ ! -L "$1/$name" ] || return 1
        # All names come from the pinned manifest; reject linked parents too.
        part=$name
        while [ "$part" != "${part%/*}" ]; do
            part=${part%/*}; [ ! -L "$1/$part" ] || return 1
        done
    done < "$1/payload.sha256"
    # Single-process batch SHA-256 verification (8x faster on NX500 than per-file forks).
    (cd "$1" && $SHA_CMD -c payload.sha256 >/dev/null 2>&1)
}

mode=${1:-install}
case "$mode" in check|install) ;; *) fail USAGE_INSTALL_OR_CHECK;; esac
if [ "$mode" = check ]; then
    verify "$DST" || fail VERIFY_FAILED
    printf 'RESULT=PAYLOAD_VERIFIED\nACTIVATED=false\n'; exit 0
fi
if [ -z "${GAMMA_SRC:-}" ]; then
    if [ ! -d "$SRC" ] && [ -d "$ALT_SRC" ]; then
        fail VARIANT_MISMATCH
    fi
else
    case "$SRC" in
    *log117-reframe*) [ "$VARIANT" = reframe ] || fail VARIANT_MISMATCH ;;
    esac
fi
grep -q '^NX500$' "$VERSION" && grep -q '^1.12$' "$VERSION" || fail UNSUPPORTED_FIRMWARE
verify "$SRC" || fail SOURCE_VERIFY_FAILED
[ ! -e "$RUN/clean-log.policy" ] && [ ! -e "$RUN/session/ready" ] && [ ! -e "$RUN/clean-log-command.lock" ] || fail ACTIVE_GAMMA_SESSION
if verify "$DST"; then
    printf 'RESULT=ALREADY_INSTALLED\nACTIVATED=false\n'; exit 0
fi
parent=${DST%/*}
[ -d "$parent" ] && [ ! -L "$parent" ] && [ ! -L "$DST" ] || fail TARGET_UNAVAILABLE
lock=$parent/.gamma-install.lock
mkdir "$lock" 2>/dev/null || fail INSTALL_BUSY
stage=$parent/.gamma-log117-new-$$
backup=$parent/gamma-before-log117-$(date +%Y%m%d%H%M%S)-$$
trap 'rm -rf "$stage" 2>/dev/null || :; rmdir "$lock" 2>/dev/null || :' 0
mkdir "$stage" || fail STAGING_FAILED
while read -r expected name; do
    [ -n "${expected:-}" ] && [ -n "${name:-}" ] || continue
    case "$name" in
        */*)
            sub="$stage/${name%/*}"
            [ -d "$sub" ] || mkdir -p "$sub" || fail MKDIR_FAILED
            ;;
    esac
    cp "$SRC/$name" "$stage/$name" || fail COPY_FAILED
done < "$SRC/payload.sha256"
cp "$SRC/payload.sha256" "$stage/payload.sha256" || fail COPY_FAILED
# Batch permissions (2 chmod calls instead of 32 per-file forks)
set --
for _f in "$stage"/*.sh "$stage"/bin/* "$stage"/compat/*; do
    [ -f "$_f" ] && set -- "$@" "$_f"
done
[ $# -gt 0 ] && chmod 755 "$@" || :
set --
for _f in "$stage"/LICENSE "$stage"/NOTICE.md "$stage"/STRENGTHS_NOTICE.md "$stage"/payload.sha256 "$stage"/data/* "$stage"/data/*/*; do
    [ -f "$_f" ] && set -- "$@" "$_f"
done
[ $# -gt 0 ] && chmod 644 "$@" || :
verify "$stage" || fail STAGED_VERIFY_FAILED
# Preserve runtime-owned state when replacing an installed RC5 tree.
if [ -e "$DST/state" ]; then
    [ -d "$DST/state" ] && [ ! -L "$DST/state" ] || fail STATE_CONFLICT
    cp -a "$DST/state" "$stage/state" || fail STATE_COPY_FAILED
fi
if [ -e "$DST" ]; then mv "$DST" "$backup" || fail BACKUP_RENAME_FAILED; fi
if ! mv "$stage" "$DST"; then
    [ ! -e "$backup" ] || mv "$backup" "$DST"
    fail PUBLISH_FAILED
fi
# 只保留最近 2 份历史备份，避免多次升级把 p14 内部闪存写满
_keep=0
for _old in $(ls -1dr "$parent"/gamma-before-log117-* 2>/dev/null); do
    [ -d "$_old" ] || continue
    _keep=$((_keep + 1))
    [ "$_keep" -le 2 ] || rm -rf "$_old" 2>/dev/null || :
done
sync
printf 'RESULT=INSTALLED\nPROFILE=%s\nVARIANT=%s\nACTIVATED=false\nBACKUP=%s\n' "$PROFILE" "$VARIANT" "$backup"
