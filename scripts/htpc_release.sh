#!/usr/bin/env bash
# Publishes an htpc AppImage build as a signed release, which the HTPC suite installs only when its key signed it.
#   scripts/htpc_release.sh <run id> <tag>
# Gets the AppImage from the run's build-Linux-AppImage-x86_64 artifact. When a run on the build-pc runner built it but
# couldn't upload it, it copies the AppImage from that runner's workspace instead and uploads it from here.
# Signs with the key in $HTPC_SIGNING_KEY (default ~/.ssh/azahar-htpc-signing) under the sunshine-htpc namespace.
set -euo pipefail
run=${1:?run id}
tag=${2:?tag, like 2026.914.233613-htpc2}
repo=jsphgei-dot/sunshine-htpc
key=${HTPC_SIGNING_KEY:-$HOME/.ssh/azahar-htpc-signing}
builder=${HTPC_RUNNER:-build-pc}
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

commit=$(gh run view "$run" --repo "$repo" --json headSha --jq .headSha)
gh release create "$tag" "$app" "$app.sig" --repo "$repo" --target "$commit" --title "sunshine-htpc $tag" \
    --notes "Sunshine with the htpc patches, built by run $run from $commit. The HTPC suite checks \`sunshine-htpc.AppImage.sig\` before installing it."
echo "released $tag"
