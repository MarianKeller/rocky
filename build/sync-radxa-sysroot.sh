#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "Usage: $0 [user@]radxa-host" >&2
    exit 2
fi

remote="$1"
target="${RADXA_SYSROOT:-}"

if [[ -z "$target" ]]; then
    echo "Error: RADXA_SYSROOT is not set." >&2
    exit 1
fi

target="$(realpath -m -- "$target")"
case "$target" in
    /|/bin|/etc|/lib|/usr|/usr/lib)
        echo "Error: refusing to use unsafe sysroot target '$target'." >&2
        exit 1
        ;;
esac

for tool in rsync ssh; do
    command -v "$tool" >/dev/null || {
        echo "Error: required tool '$tool' is not installed." >&2
        exit 1
    }
done

mkdir -p "$target/lib" "$target/usr/include" "$target/usr/lib" "$target/etc"

echo "Synchronizing Radxa OS sysroot from $remote into $target"
echo "Absolute symlinks are copied as their target files so the sysroot is self-contained."
library_excludes=(
    --exclude='/modules/'
    --exclude='/ssl/private/'
    --exclude='/cups/backend/cups-brf'
)
rsync -aL --info=progress2 "${library_excludes[@]}" "$remote:/lib/" "$target/lib/"
rsync -aL --info=progress2 "$remote:/usr/include/" "$target/usr/include/"
rsync -aL --info=progress2 "${library_excludes[@]}" "$remote:/usr/lib/" "$target/usr/lib/"
rsync -aL "$remote:/etc/os-release" "$target/etc/os-release"

echo "Sysroot synchronization complete."
