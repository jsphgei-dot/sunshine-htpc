#!/usr/bin/env bash
# Publishes an htpc AppImage build as a signed release, which the HTPC suite installs only when its key signed it.
#   scripts/htpc_release.sh <run id> <tag>
# Gets the AppImage from the run's build-Linux-AppImage-x86_64 artifact. When a run on the build-pc runner built it but
# couldn't upload it, it copies the AppImage from that runner's workspace instead and uploads it from here.
# Signs with the key in $HTPC_SIGNING_KEY (default ~/.ssh/azahar-htpc-signing) under the sunshine-htpc namespace.
# With HTPC_WINDOWS_ZIP set to a tested zip from scripts/htpc_windows_build.sh, the release carries it and its signature
# too, as sunshine-htpc-windows-x64.zip, which the suite installs on Windows. Build it from the same commit.
set -euo pipefail
run=${1:?run id}
tag=${2:?tag, like 2026.914.233613-htpc2}
repo=jsphgei-dot/sunshine-htpc
key=${HTPC_SIGNING_KEY:-$HOME/.ssh/azahar-htpc-signing}
# The PC the runner is on as an SSH target, kept out of this public repo
builder=${HTPC_RUNNER:-$(cat ~/.config/sunshine-htpc/runner 2>/dev/null || true)}
workspace=/home/runner/actions-runner/_work/sunshine-htpc/sunshine-htpc/artifacts
[ -f "$key" ] || { echo "no signing key at $key" >&2; exit 1; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
app=$work/sunshine-htpc.AppImage

if gh run download "$run" --repo "$repo" -n build-Linux-AppImage-x86_64 -D "$work/artifact" 2>/dev/null; then
    found=$(find "$work/artifact" -name '*.AppImage' | head -1)
else
    echo "the run has no artifact, so copying the AppImage from the runner on build-pc"
    name=$(ssh -o ConnectTimeout=15 "$builder" "wsl -d htpc-runner -u runner -- sh -c 'ls $workspace/*.AppImage'" | tr -d '\r' | head -1)
    [ -n "$name" ] || { echo "no AppImage in the runner's workspace either" >&2; exit 1; }
    found=$work/$(basename "$name")
    ssh "$builder" "wsl -d htpc-runner -u runner -- cat '$name'" > "$found"
fi
[ -s "${found:-}" ] || { echo "no AppImage found" >&2; exit 1; }
case $(basename "$found") in
    *"_${tag}_"*) ;;
    *) echo "$(basename "$found") isn't the build for $tag" >&2; exit 1 ;;
esac
mv "$found" "$app"
chmod +x "$app"
head -c 4 "$app" | od -An -c | grep -q 'E   L   F' || { echo "the download isn't an AppImage" >&2; exit 1; }

ssh-keygen -q -Y sign -f "$key" -n sunshine-htpc "$app"
# The same check the suite runs, against the key's own public half
printf 'sunshine-htpc %s\n' "$(cut -d' ' -f1,2 "$key.pub")" > "$work/signers"
ssh-keygen -q -Y verify -f "$work/signers" -I sunshine-htpc -n sunshine-htpc -s "$app.sig" < "$app" >/dev/null
assets=("$app" "$app.sig")
if [ -n "${HTPC_WINDOWS_ZIP:-}" ]; then
    zip=$work/sunshine-htpc-windows-x64.zip
    cp "$HTPC_WINDOWS_ZIP" "$zip"
    unzip -l "$zip" | grep -q ' Sunshine/sunshine.exe$' || { echo "$HTPC_WINDOWS_ZIP has no Sunshine/sunshine.exe" >&2; exit 1; }
    ssh-keygen -q -Y sign -f "$key" -n sunshine-htpc "$zip"
    ssh-keygen -q -Y verify -f "$work/signers" -I sunshine-htpc -n sunshine-htpc -s "$zip.sig" < "$zip" >/dev/null
    assets+=("$zip" "$zip.sig")
fi

commit=$(gh run view "$run" --repo "$repo" --json headSha --jq .headSha)
gh release create "$tag" "${assets[@]}" --repo "$repo" --target "$commit" --title "sunshine-htpc $tag" \
    --notes "Sunshine with the htpc patches, built by run $run from $commit. The HTPC suite checks each file's \`.sig\` before installing it."
echo "released $tag"
