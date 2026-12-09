#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat >&2 <<EOF
Usage: $0 [user@]radxa-host [executable [arguments...]]

Copies the staged ARM64 installation to the Radxa board and runs an executable.
The executable defaults to rocky_simple.

Environment variables:
  ROCKY_RADXA_INSTALL_DIR  Local staged install directory
  ROCKY_RADXA_BUILD_DIR    Local CMake build directory (for PROJ/GDAL data)
  ROCKY_RADXA_REMOTE_DIR   Destination on the board (default: .local/rocky-radxa)
  RADXA_DISPLAY            Remote DISPLAY value (default: :0; empty preserves remote value)
EOF
}

if (( $# < 1 )); then
    usage
    exit 2
fi

remote="$1"
shift

if [[ ! "$remote" =~ ^[A-Za-z0-9_.:@-]+$ ]] || [[ "$remote" == -* ]]; then
    echo "Error: invalid SSH destination: $remote" >&2
    exit 2
fi

executable="${1:-rocky_simple}"
if (( $# > 0 )); then
    shift
fi
executable_args=("$@")

if [[ ! "$executable" =~ ^[A-Za-z0-9._-]+$ ]]; then
    echo "Error: executable must be a name from the install bin directory." >&2
    exit 2
fi

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cache_root="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
install_dir="${ROCKY_RADXA_INSTALL_DIR:-$script_dir/install-radxa}"
build_dir="${ROCKY_RADXA_BUILD_DIR:-$script_dir/arm64-radxa-linux}"
remote_dir="${ROCKY_RADXA_REMOTE_DIR:-.local/rocky-radxa}"
target_triplet="arm64-radxa-linux-release"

# The devcontainer may build in its native cache because mounted workspace
# filesystems do not always support the permissions vcpkg needs.
if [[ -z "${ROCKY_RADXA_INSTALL_DIR:-}" && ! -d "$install_dir/bin" &&
      -d "$cache_root/install/bin" ]]; then
    install_dir="$cache_root/install"
fi
if [[ -z "${ROCKY_RADXA_BUILD_DIR:-}" &&
      ! -d "$build_dir/vcpkg_installed/$target_triplet" &&
      -d "$cache_root/build/vcpkg_installed/$target_triplet" ]]; then
    build_dir="$cache_root/build"
fi

dependency_share_dir="$build_dir/vcpkg_installed/$target_triplet/share"
local_executable="$install_dir/bin/$executable"

if [[ ! "$remote_dir" =~ ^/?[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$ ]] ||
   [[ "/$remote_dir/" == *"/../"* ]]; then
    echo "Error: ROCKY_RADXA_REMOTE_DIR must be a simple relative or absolute path without '..'." >&2
    exit 2
fi

for tool in file rsync ssh; do
    command -v "$tool" >/dev/null || {
        echo "Error: required tool '$tool' is not installed." >&2
        exit 1
    }
done

if [[ ! -x "$local_executable" ]]; then
    echo "Error: ARM64 executable not found: $local_executable" >&2
    echo "Build and install it first with build/build-radxa.sh." >&2
    exit 1
fi

if ! file "$local_executable" | grep -qE 'ELF 64-bit.*ARM aarch64'; then
    echo "Error: refusing to deploy a non-AArch64 executable: $local_executable" >&2
    exit 1
fi

for data_dir in proj gdal; do
    if [[ ! -d "$dependency_share_dir/$data_dir" ]]; then
        echo "Error: dependency data directory not found: $dependency_share_dir/$data_dir" >&2
        echo "Configure the Radxa build first with build/configure-radxa.sh." >&2
        exit 1
    fi
done

# Quote a value for the POSIX shell that OpenSSH invokes remotely.
shell_quote() {
    local value="${1//\'/\'\\\'\'}"
    printf "'%s'" "$value"
}

remote_dir_q="$(shell_quote "$remote_dir")"
remote_executable_q="$(shell_quote "./bin/$executable")"
display="${RADXA_DISPLAY-:0}"

# Reuse one authenticated SSH connection for mkdir, both rsync transfers, and
# execution. This avoids repeated password prompts when SSH keys are not set up.
control_dir="$(mktemp -d)"
control_path="$control_dir/ssh-control"
ssh_options=(
    -o ControlMaster=auto
    -o ControlPersist=60
    -o "ControlPath=$control_path"
)
rsync_ssh="ssh -o ControlMaster=auto -o ControlPersist=60 -o ControlPath=$control_path"

cleanup() {
    ssh "${ssh_options[@]}" -O exit "$remote" >/dev/null 2>&1 || true
    rm -f -- "$control_path"
    rmdir -- "$control_dir" 2>/dev/null || true
}
trap cleanup EXIT

echo "Deploying $executable to $remote:$remote_dir"
ssh "${ssh_options[@]}" "$remote" \
    "mkdir -p -- $remote_dir_q $(shell_quote "$remote_dir/share/proj") $(shell_quote "$remote_dir/share/gdal")"

rsync -a --info=progress2 -e "$rsync_ssh" \
    "$install_dir/" "$remote:$remote_dir/"
rsync -a --info=progress2 -e "$rsync_ssh" \
    "$dependency_share_dir/proj/" "$remote:$remote_dir/share/proj/"
rsync -a --info=progress2 -e "$rsync_ssh" \
    "$dependency_share_dir/gdal/" "$remote:$remote_dir/share/gdal/"
rsync -a --info=progress2 -e "$rsync_ssh" \
    "$script_dir/launch-rocky-demo.sh" "$remote:$remote_dir/launch-rocky-demo.sh"

remote_command="cd -- $remote_dir_q"
remote_command+=" && export LD_LIBRARY_PATH=\"\$PWD/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}\""
remote_command+=" && export ROCKY_FILE_PATH=\"\$PWD/share/rocky\""
remote_command+=" && export PROJ_DATA=\"\$PWD/share/proj\""
remote_command+=" && export GDAL_DATA=\"\$PWD/share/gdal\""
remote_command+=" && export NODEVICE_SELECT=\"\${NODEVICE_SELECT:-1}\""
remote_command+=" && if [ -f \"\$PWD/share/vulkan/implicit_layer.d/VkLayer_window_system_integration.json\" ]; then export XDG_DATA_HOME=\"\$PWD/share\" VK_ICD_FILENAMES=\"\${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/mali.json}\"; fi"
if [[ -n "$display" ]]; then
    remote_command+=" && export DISPLAY=$(shell_quote "$display")"
fi
remote_command+=" && exec $remote_executable_q"
for argument in "${executable_args[@]}"; do
    remote_command+=" $(shell_quote "$argument")"
done

echo "Running $executable on $remote"
ssh -tt "${ssh_options[@]}" "$remote" "$remote_command"
