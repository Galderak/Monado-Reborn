// Embedded so portable launchers and read-only AppImages need no adjacent scripts.
// Paths are positional arguments, never interpolated into shell source.
static constexpr char texture_bootstrap[] = R"XCDE(
set -eu
umask 077
action=$1 dump=$2 mods=$3 cache=$4 url=$5 digest=$6 bytes=$7
fail() { echo "$*" >&2; exit 1; }
[[ $(uname -m) == x86_64 ]] || fail "The texture worker requires Linux x86-64."
if [[ $action == generate ]]; then
    [[ -d "$dump/romfs" && -f "$dump/exefs/main" ]] || fail "Select an extracted Switch 1 game first."
    [[ ! -e "$mods/upscaled-textures" ]] || fail "upscaled-textures already exists."
fi
mkdir -p -- "$cache" "$mods"
exec 9>"$cache/job.lock"
flock -n 9 || fail "Another texture job is running."
cancel="$cache/cancel"
report="$mods/.xcde-hd-status"
if [[ $action == ultra-* ]]; then
    [[ $action =~ ^ultra-([1-9]|[1-9][0-9]|1[0-9][0-9]|2[0-4][0-9]|25[0-6])$ ]] || fail "Invalid Ultra selection."
    [[ $action == ultra-256 || -f "$dump" || ( -d "$dump/romfs" && -f "$dump/exefs/main" ) ]] || fail "Select an extracted game first."
    mkdir -p -- "$mods/.ultra-work"
    cancel="$mods/.ultra-work/stop"
    report="$mods/.ultra-work/status"
fi
rm -f -- "$cancel"
bundle="$cache/$digest.tar.gz"
work=$(mktemp -d "$cache/job.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
status() {
    printf '%s\n' "$1" >"$report.$$"
    mv -fT -- "$report.$$" "$report"
}
verified() {
    [[ -f $1 && ! -L $1 && $(stat -c %s -- "$1") == "$bytes" ]] &&
        [[ $(sha256sum <"$1") == "$digest  -" ]]
}
if [[ $action == generate ]]; then
    status "P|Checking the upscaler cache..."
    if [[ ! -d "$mods/.xcde-hd-staging" ]]; then
        free=$(df -Pk -- "$mods" | awk 'END {print $4}')
        ((free >= 9*1024*1024)) || fail "Allow 9 GiB free for textures."
    fi
fi
if ! verified "$bundle"; then
    [[ $action == generate || $action == ultra-* ]] || fail "The cached upscaler needed for safe removal is missing or damaged."
    command -v curl >/dev/null || fail "The system downloader (curl) is unavailable."
    free=$(df -Pk -- "$cache" | awk 'END {print $4}')
    ((free >= 640*1024)) || fail "Allow 640 MiB free in the launcher data folder."
    part=$work/download
    status "D|0|Downloading upscaler from GitHub..."
    curl -q --proto '=https' --proto-redir '=https' -fLsS --retry 2 --connect-timeout 20 \
         --speed-limit 1024 --speed-time 90 --max-filesize "$bytes" -o "$part" "$url" &
    child=$!
    while kill -0 "$child" 2>/dev/null; do
        if [[ -f "$cancel" ]]; then
            kill "$child" 2>/dev/null || :
            wait "$child" || :
            status "Download stopped. Click Upscale textures to retry."
            exit 0
        fi
        n=$(stat -c %s -- "$part" 2>/dev/null || echo 0)
        status "D|$((n*1000/bytes))|Downloading upscaler from GitHub · $((n/1048576)) / $(((bytes+1048575)/1048576)) MiB"
        sleep 0.4
    done
    wait "$child" || fail "Could not download the GitHub upscaler release. Check the connection and retry."
    status "P|Verifying upscaler download..."
    verified "$part" || fail "Upscaler checksum mismatch. The download was discarded. Retry."
    mv -fT -- "$part" "$bundle"
fi
[[ $action != generate && $action != ultra-* ]] || status "P|Preparing the verified upscaler..."
tar -xzf "$bundle" --no-same-owner -C "$work" || fail "Could not unpack the upscaler. Check free disk space."
export PATH="$work/bin:$PATH"
if [[ $action == ultra-* ]]; then
    [[ ! -f "$cancel" ]] || { status "Ultra stopped."; exit 0; }
    "$work/build/ultra-python/bin/python3.13" -EsB "$work/tools/texture_pack/ultra_worker.py" "$dump" "$mods" --mask "${action#ultra-}"
    exit 0
fi
python="$work/runtime/bin/python3.13"
if [[ $action == generate ]]; then
    [[ ! -f "$cache/cancel" ]] || { status "Download stopped. Click Upscale textures to retry."; exit 0; }
    "$python" -EsB "$work/tools/texture_pack/generate.py" "$dump" --mods "$mods" --enable
else
    "$python" -EsB "$work/tools/texture_pack/remove.py" "$mods" "$dump" "$action"
fi
)XCDE";
