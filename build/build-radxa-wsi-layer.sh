#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
source_dir="$(cd -- "$script_dir/.." && pwd)"
cache_root="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
rocky_build_dir="${ROCKY_RADXA_BUILD_DIR:-$script_dir/arm64-radxa-linux}"
install_dir="${ROCKY_RADXA_INSTALL_DIR:-$script_dir/install-radxa}"
target_triplet="arm64-radxa-linux-release"

if [[ -z "${RADXA_SYSROOT:-}" || ! -d "$RADXA_SYSROOT" ]]; then
    echo "Error: RADXA_SYSROOT must name the sysroot copied from the Radxa board." >&2
    exit 1
fi

if [[ -z "${ROCKY_RADXA_BUILD_DIR:-}" &&
      ! -d "$rocky_build_dir/vcpkg_installed/$target_triplet" &&
      -d "$cache_root/build/vcpkg_installed/$target_triplet" ]]; then
    rocky_build_dir="$cache_root/build"
fi
if [[ -z "${ROCKY_RADXA_INSTALL_DIR:-}" && ! -d "$install_dir/bin" &&
      -d "$cache_root/install/bin" ]]; then
    install_dir="$cache_root/install"
fi

dependency_dir="$rocky_build_dir/vcpkg_installed/$target_triplet"
vulkan_include="$dependency_dir/include"
wsi_root="$cache_root/wsi-layer"
wsi_source="$wsi_root/source"
wsi_build="$wsi_root/build"
panel_wsi_build="$wsi_root/panel-wsi"
link_dir="$wsi_root/link"
wsi_commit="d48decd368ecef2278a2dbf780d4ea36089e4d04"

for tool in cmake file ninja git sha256sum pkg-config aarch64-linux-gnu-gcc aarch64-linux-gnu-g++ \
    aarch64-linux-gnu-readelf; do
    command -v "$tool" >/dev/null || {
        echo "Error: required tool '$tool' is not installed." >&2
        exit 1
    }
done

host_headers=(
    /usr/include/X11/Xlib-xcb.h
    /usr/include/X11/extensions/Xrandr.h
    /usr/include/xcb/present.h
    /usr/include/xf86drm.h
)
for header in "${host_headers[@]}"; do
    if [[ ! -f "$header" ]]; then
        echo "Error: required build header is missing: $header" >&2
        echo "Install the host build requirements with:" >&2
        echo "  sudo apt-get install libdrm-dev libx11-dev libx11-xcb-dev libxrandr-dev" \
            "libxcb-shm0-dev libxcb-sync-dev libxcb-present-dev" >&2
        exit 1
    fi
done

if [[ ! -f "$vulkan_include/vulkan/vulkan.h" ]]; then
    echo "Error: Radxa Vulkan headers not found under $vulkan_include." >&2
    echo "Configure the main Radxa build first with build/configure-radxa.sh." >&2
    exit 1
fi

target_library_dir="$RADXA_SYSROOT/usr/lib/aarch64-linux-gnu"
library_links=(
    "libxcb.so:libxcb.so.1"
    "libxcb-shm.so:libxcb-shm.so.0"
    "libxcb-present.so:libxcb-present.so.0"
    "libxcb-sync.so:libxcb-sync.so.1"
    "libX11-xcb.so:libX11-xcb.so.1"
    "libX11.so:libX11.so.6"
    "libXrandr.so:libXrandr.so.2"
    "libdrm.so:libdrm.so.2"
)

mkdir -p "$wsi_root" "$wsi_build" "$link_dir" "$install_dir"
for library_link in "${library_links[@]}"; do
    link_name="${library_link%%:*}"
    target_name="${library_link#*:}"
    target_path="$target_library_dir/$target_name"
    if [[ ! -f "$target_path" ]]; then
        echo "Error: target library is missing from the sysroot: $target_path" >&2
        exit 1
    fi
    ln -sfn "$target_path" "$link_dir/$link_name"
done

if [[ ! -d "$wsi_source/.git" ]]; then
    git clone https://github.com/zeyadadev/vulkan-wsi-layer.git "$wsi_source"
fi
# Keep cached worktrees for different revisions separate. An older, already patched checkout
# cannot accept an updated presenter patch, and resetting it could discard local edits.
patches=(
    vulkan-wsi-layer-no-present-timing.patch vulkan-wsi-layer-x11-recycle.patch
    vulkan-wsi-layer-x11-sync-fd.patch vulkan-wsi-layer-native-acquire.patch
    vulkan-wsi-layer-build-type.patch vulkan-wsi-layer-x11-copy.patch
    vulkan-wsi-layer-x11-present.patch vulkan-wsi-layer-panel-dmabuf.patch
    vulkan-wsi-layer-checked-reuse.patch vulkan-wsi-layer-headless-panel.patch vulkan-wsi-layer-headless-libdrm.patch
)
patch_key="$(cd "$script_dir/patches" && sha256sum "${patches[@]}" | sha256sum)"
worktree="$wsi_root/source-${wsi_commit:0:12}-${patch_key:0:16}"
if [[ ! -f "$worktree/.git" ]]; then
    git -C "$wsi_source" worktree add --detach "$worktree" "$wsi_commit"
fi
wsi_source="$worktree"
# Later patches can change earlier hunks. Compose the complete series in a private index
# and compare its final tree without resetting or staging any edits in the cached checkout.
(
    cd "$wsi_source"
    scratch="$(mktemp -d)"
    trap 'rm -f -- "$scratch/index" "$scratch/index.lock"; rmdir -- "$scratch"' EXIT
    export GIT_INDEX_FILE="$scratch/index"
    git read-tree "$wsi_commit"
    for patch_name in "${patches[@]}"; do
        git apply --cached "$script_dir/patches/$patch_name"
    done
    expected="$(git write-tree)"
    unset GIT_INDEX_FILE
    if ! git diff --quiet "$expected" --; then
        if ! git diff --quiet "$wsi_commit" --; then
            echo "Error: unexpected edits in $wsi_source. Leaving the checkout untouched." >&2
            exit 1
        fi
        git diff --binary "$wsi_commit" "$expected" -- | git apply
        git diff --exit-code "$expected" --
    fi
)

# Build both layer variants from the same pinned worktree into separate install roots.
build_wsi() {
    local directory="$1" prefix="$2" with_x11="$3" allocator="$4" includes library
    includes="-I$script_dir/rocky-benchmark -I$source_dir/src/apps/rocky_benchmark/telemetry"
    cmake --fresh -S "$wsi_source" -B "$directory" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DCMAKE_TOOLCHAIN_FILE="$source_dir/cmake/toolchains/radxa-rk3588.cmake" \
        -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DVULKAN_CXX_INCLUDE="$vulkan_include" \
        -DBUILD_WSI_HEADLESS=ON \
        -DBUILD_WSI_X11="$with_x11" \
        -DBUILD_WSI_WAYLAND=OFF \
        -DBUILD_WSI_DISPLAY=OFF \
        -DSELECT_EXTERNAL_ALLOCATOR="$allocator" \
        -DWSIALLOC_MEMORY_HEAP_NAME=system \
        -DCMAKE_C_FLAGS="-I/usr/include -I/usr/include/libdrm -I$vulkan_include" \
        -DCMAKE_CXX_FLAGS="$includes -I/usr/include -I/usr/include/libdrm -I$vulkan_include" \
        -DCMAKE_SHARED_LINKER_FLAGS="-L$link_dir"
    cmake --build "$directory"
    cmake --install "$directory"
    library="$prefix/share/vulkan/implicit_layer.d/libVkLayer_window_system_integration.so"
    if ! file "$library" | grep -qE 'ELF 64-bit.*ARM aarch64'; then
        echo "Error: WSI layer is not an AArch64 shared library: $library" >&2
        exit 1
    fi
}

echo "Building the desktop Vulkan WSI layer for Radxa"
build_wsi "$wsi_build" "$install_dir" ON dma_buf_heaps
echo "Building the headless Vulkan WSI layer for the dedicated panel"
build_wsi "$panel_wsi_build" "$install_dir/panel" OFF none

panel_library="$install_dir/panel/share/vulkan/implicit_layer.d/libVkLayer_window_system_integration.so"
panel_dynamic="$(aarch64-linux-gnu-readelf -d "$panel_library")"
if grep -Eq 'NEEDED.*\[lib(X|xcb)' <<<"$panel_dynamic"; then
    echo "Error: the headless panel WSI layer links an X11 library: $panel_library" >&2
    exit 1
fi

echo "Installed the desktop and headless Radxa WSI layers into $install_dir and $install_dir/panel"

# The dedicated bench requires a native FreeType runtime in the board sysroot. Desktop builds stay independent.
if [[ "${ROCKY_BUILD_PANEL_SUPERVISOR:-0}" == 1 ]]; then
    cmake --fresh -S "$script_dir/rocky-benchmark/supervisor" -B "$wsi_root/panel" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DROCKY_ENABLE_GCC_WARNINGS="${ROCKY_ENABLE_GCC_WARNINGS:-OFF}" \
        -DCMAKE_TOOLCHAIN_FILE="$source_dir/cmake/toolchains/radxa-rk3588.cmake" \
        -DCMAKE_INSTALL_PREFIX="$install_dir" \
        -DROCKY_PANEL_QT_INCLUDE="${ROCKY_PANEL_QT_INCLUDE:-}" \
        -DROCKY_DEPENDENCY_INCLUDE="$dependency_dir/include"
    if [[ "${ROCKY_CI_CLEAN_DISPLAY:-0}" == 1 ]]; then
        cmake --build "$wsi_root/panel" --target clean
    fi
    cmake --build "$wsi_root/panel" --target install
fi
