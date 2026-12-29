#!/usr/bin/env bash
# Takes the screenshots of rill.zainou.com from the checked-out commit: scripts/website-screens.sh [OUT_DIR] [THEME...]
# Needs Omarchy for its themes, the packages that build Rill, ImageMagick and Python. Nothing appears on the desktop,
# and your own library and settings are not used.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:-$root/website/public/screens}")
shift || true
cd "$root"
omarchy=/usr/share/omarchy/themes
# The page offers these themes.
mapfile -t themes < <(sed -nE "s/^  '([a-z-]+)': \[\".*/\1/p" website/public/page.js)
[[ $# == 0 ]] || themes=("$@")
[[ ${#themes[@]} != 0 ]] || { echo "Found no themes in website/public/page.js" >&2; exit 1; }
for theme in "${themes[@]}"; do
    [[ -d $omarchy/$theme ]] || { echo "Omarchy has no theme $theme in $omarchy" >&2; exit 1; }
done

[[ -z $(git status --porcelain -- src) ]] || echo "Building $(git rev-parse --short HEAD) without your uncommitted changes" >&2
build=$root/build/website-screens
mkdir -p "$build"
rm -rf "$build/src"
git clone --quiet . "$build/src"
# Rill's preview for Omarchy starts with an empty library in memory. In this copy it opens the sample one.
main=$build/src/src/app/main.cpp
sed -i 's/preview ? QStringLiteral(":memory:")/preview ? qEnvironmentVariable("SAMPLE_LIBRARY")/' "$main"
grep -q SAMPLE_LIBRARY "$main" || { echo "The preview's library in src/app/main.cpp has changed. Update this script" >&2; exit 1; }
cmake -S "$build/src" -B "$build/out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=OFF >/dev/null
nice cmake --build "$build/out" --target rill >"$build/build.log" || { tail -40 "$build/build.log" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$out"
export root out work omarchy app=$build/out/src/app/rill

# take VIEW THEME: one picture, in a home of its own.
take() (
    set -euo pipefail
    case $1 in   # library, size of the window, keys to press, size of the picture
        t) sample=reader window=1320x800 keys="J" size=1980x1200 ;;
        s) sample=reader window=480x800 keys="J Return" size=720x1200 ;;
        r) sample=later window=900x620 keys="Left J J Right J" size=1440x992 ;;
        q) sample=later window=480x640 keys="Left J J Right J Return" size=720x960 ;;
        empty) sample="" window=480x640 keys="" ;;
    esac
    home=$work/$1-$2
    current=$home/.local/state/omarchy/current
    mkdir -p "$home/tmp" "$current" "$home/.config/omarchy"
    ln -s "$omarchy/$2" "$current/theme"
    echo "$2" > "$current/theme.name"
    printf '[font]\nbase-size = 13\n' > "$home/.config/omarchy/shell.toml"
    if [[ $sample ]]; then
        cp "$work/empty.db" "$home/sample.db"
        python3 "$root/scripts/website-screens/seed.py" "$home/sample.db" "$sample"
    fi
    env HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" XDG_DATA_HOME="$home/.local/share" \
        XDG_STATE_HOME="$home/.local/state" TMPDIR="$home/tmp" LC_ALL=en_US.UTF-8 SAMPLE_LIBRARY="$home/sample.db" \
        QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_SCALE_FACTOR=2 QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu \
        OMARCHY_LOOK_SIZE=$window OMARCHY_LOOK_KEYS="$keys" OMARCHY_LOOK_DELAY_MS=1300 \
        OMARCHY_LOOK_SCREENSHOT="$home/screen.png" timeout 40 "$app" 2> "$home/log" ||
        { echo "Could not take $1-$2" >&2; tail -5 "$home/log" >&2; exit 1; }
    if [[ $sample ]]; then
        magick "$home/screen.png" -alpha off -filter Lanczos -resize "$size!" -strip -quality 84 -define webp:method=6 \
            "$out/$1-$2.webp"
    else cp "$home/sample.db" "$work/empty.db"; fi
)
export -f take

take empty "${themes[0]}"   # Rill makes the empty library that the samples go into
for theme in "${themes[@]}"; do printf '%s\n' "t $theme" "s $theme" "r $theme" "q $theme"; done |
    xargs -P 8 -L 1 bash -c 'take "$@"' take
echo "Took $((4 * ${#themes[@]})) pictures of $(git describe --tags --always) in $out"
