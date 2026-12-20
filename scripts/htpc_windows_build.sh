#!/usr/bin/env bash
# Builds the Windows x64 zip of this checkout on a Windows PC over SSH, natively with its own MSYS2 (UCRT64), and brings
# the zip back to ~/.cache/sunshine-htpc/sunshine-htpc-windows-x64.zip for testing. For test builds: the published
# builds come from the htpc Windows workflow
#
# The builder is one line in ~/.config/sunshine-htpc/windows-builder: the SSH target, then the builder's folder on that
# PC, for example: user@windows-pc F:\htpc-builder
# Set it up once with scripts/htpc_windows_build.sh --setup. That puts a separate MSYS2 in <folder>\msys64 (never a
# shared C:\msys64, whose packages a full update would change), Windows' own Node.js in <folder>\node (Sunshine's web
# UI bundler won't run on MSYS2's Node.js), and a clone of the fork with its submodules in <folder>\sunshine-htpc.
# The clone and its build folder stay between builds, so a build only sends this checkout's commits that the clone
# lacks plus its uncommitted changes, and ninja rebuilds only what changed
#
#   scripts/htpc_windows_build.sh [version]   the version stamped into the build, 0.0.0-htpc-test by default
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
work=${XDG_CACHE_HOME:-$HOME/.cache}/sunshine-htpc
config=${SUNSHINE_BUILDER_CONFIG:-${XDG_CONFIG_HOME:-$HOME/.config}/sunshine-htpc/windows-builder}
repo=https://github.com/jsphgei-dot/sunshine-htpc.git

read -r target folder < "$config" 2>/dev/null || { echo "no builder in $config" >&2; exit 2; }
# Builds on one PC take turns: a second one started from this PC waits here and starts when the first ends
mkdir -p "${XDG_CACHE_HOME:-$HOME/.cache}/htpc-build-locks"
exec 8>"${XDG_CACHE_HOME:-$HOME/.cache}/htpc-build-locks/${target#*@}.lock"
flock -n 8 || { echo "waiting for the build already running on ${target#*@}"; flock 8; }
# The folder as MSYS2 writes it: F:\htpc-builder becomes /f/htpc-builder
drive=${folder%%:*}
root="/${drive,,}$(printf '%s' "${folder#*:}" | tr '\\' /)"

# Runs bash with the script on stdin on the builder, in a UCRT64 login shell of the builder's own MSYS2
on_builder() {
    ssh -o BatchMode=yes "$target" "set MSYSTEM=UCRT64&& set CHERE_INVOKING=1&& $folder\\msys64\\usr\\bin\\bash.exe -l -s" "$@"
}

if [ "${1:-}" = --setup ]; then
    # The first login sets MSYS2 up, but over SSH it skips pacman's keyring, so that's made here. pacman updates its own
    # core first, so the update runs twice
    on_builder <<'EOF'
set -e
[ -s /etc/pacman.d/gnupg/pubring.gpg ] || { pacman-key --init; pacman-key --populate msys2; }
# The agent pacman-key leaves running holds the SSH session open
gpgconf --kill gpg-agent || true
EOF
    # The core update closes every process of this MSYS2, the session too, so its failure is expected
    on_builder <<'EOF' || true
pacman -Syu --noconfirm
EOF
    on_builder <<EOF
set -e
pacman -Syu --noconfirm
t=ucrt-x86_64
# Upstream's list from ci-windows.yml, docs tools included, since they bring libraries the build needs too, such as
# libtiff for Qt's static TIFF plugin
pacman -S --needed --noconfirm git \
    "mingw-w64-\$t-boost" "mingw-w64-\$t-cmake" "mingw-w64-\$t-cppwinrt" "mingw-w64-\$t-curl-winssl" \
    "mingw-w64-\$t-doxygen" "mingw-w64-\$t-gcc" "mingw-w64-\$t-graphviz" "mingw-w64-\$t-miniupnpc" \
    "mingw-w64-\$t-nlohmann-json" "mingw-w64-\$t-onevpl" \
    "mingw-w64-\$t-openssl" "mingw-w64-\$t-opus" "mingw-w64-\$t-toolchain" "mingw-w64-\$t-qt6-static" \
    "mingw-w64-\$t-MinHook" "mingw-w64-\$t-ccache"
[ -d "$root/sunshine-htpc/.git" ] || git clone --recurse-submodules "$repo" "$root/sunshine-htpc"
echo setup done
EOF
    exit
fi

version=${1:-0.0.0-htpc-test}
cd "$here"
git fetch -q origin
sha=$(git rev-parse HEAD)
# Commits the builder can't fetch from GitHub go over as a bundle, and uncommitted changes as a patch and a tar of the
# new files, so an unpushed or uncommitted change is built too
bundle=""
if [ -n "$(git rev-list -1 HEAD --not --remotes=origin)" ]; then
    bundle=$(git bundle create - HEAD --not --remotes=origin 2>/dev/null | base64 -w 0)
fi
patch=$(git diff HEAD --binary | base64 -w 0)
untracked=$(git ls-files -o --exclude-standard -z | tar --null -T - -cz | base64 -w 0)
start=$SECONDS
on_builder <<EOF
set -euo pipefail
cd "$root/sunshine-htpc"
git fetch -q origin
if [ -n "$bundle" ]; then echo "$bundle" | base64 -d > ../local.bundle; git fetch -q ../local.bundle HEAD; rm ../local.bundle; fi
git checkout -q -f --detach $sha
git clean -fdq -e build
git submodule update -q --init --recursive
echo "$patch" | base64 -d | git apply --allow-empty
echo "$untracked" | base64 -d | tar -xz
# devkitPro sets LIBRARY_PATH and CPLUS_INCLUDE_PATH for all of Windows, and its older libpthread.a without
# clock_gettime64 then wins the link, which made Qt's WrapRt check fail. Cleared for this shell only, never on the PC
unset LIBRARY_PATH CPLUS_INCLUDE_PATH C_INCLUDE_PATH CPATH
# DOTNET_EXECUTABLE=OFF below skips the WiX installer setup: only the zip is made, and with .NET on the PC every
# configure after the first failed reinstalling WiX into the build folder
# A configure that failed caches its failed checks, so the next one starts from scratch
[ -f build/build.ninja ] || rm -rf build
export PATH="\$PATH:$root/node"
export BRANCH=htpc BUILD_VERSION=$version COMMIT=$sha
cmake -B build -G Ninja -S . -DBUILD_TESTS=OFF -DBUILD_DOCS=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DNPM="$root/node/npm.cmd" -DDOTNET_EXECUTABLE=OFF \
    -DSUNSHINE_ASSETS_DIR=assets -DSUNSHINE_PUBLISHER_NAME=jsphgei-dot \
    -DSUNSHINE_PUBLISHER_WEBSITE=https://github.com/jsphgei-dot/sunshine-htpc \
    -DSUNSHINE_PUBLISHER_ISSUE_URL=https://github.com/jsphgei-dot/sunshine-htpc/issues >/dev/null
# A compile job can need 1.5 GB, so a busy PC gets fewer of them than it has cores
jobs=\$((\$(sed -n 's/^MemFree: *\([0-9]*\).*/\1/p' /proc/meminfo) / 1572864))
[ "\$jobs" -ge 1 ] || jobs=1
[ "\$jobs" -le "\$(nproc)" ] || jobs=\$(nproc)
echo "building with \$jobs jobs"
ninja -C build -j "\$jobs"
cd build
rm -rf cpack_artifacts
cpack -G ZIP >/dev/null
mkdir -p "$root/out"
mv cpack_artifacts/Sunshine.zip "$root/out/sunshine-htpc-windows-x64.zip"
EOF
echo "remote build took $(( (SECONDS - start) / 60 )) min $(( (SECONDS - start) % 60 )) s"
mkdir -p "$work"
# Windows' scp takes the path with forward slashes
scp -q -o BatchMode=yes "$target:$(printf '%s' "$folder" | tr '\\' /)/out/sunshine-htpc-windows-x64.zip" "$work/sunshine-htpc-windows-x64.zip"
echo "Built $work/sunshine-htpc-windows-x64.zip on $target"
