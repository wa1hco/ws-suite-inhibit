#!/usr/bin/env bash
# Create or update the WS Suite inhibit GitHub release.
#
# Re-running for the same label replaces the .deb and .exe and retargets
# the tag at the commit that was built. The newest inhibit label becomes
# GitHub's Latest release. Older v*-inhibit releases are marked
# pre-release. Other releases are left unchanged.
set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "Usage: publish-ws-release.sh SHA ASSET_DIR LABEL" >&2
  exit 2
fi

sha="$1"
asset_dir="$2"
label="$3"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is required}"

if [ -z "${GH_TOKEN:-}${GITHUB_TOKEN:-}" ]; then
  echo "GH_TOKEN or GITHUB_TOKEN is required" >&2
  exit 2
fi
export GH_TOKEN="${GH_TOKEN:-$GITHUB_TOKEN}"

info="$(python3 "$script_dir/ws-release-identity.py" --label "$label")"
tag="$(python3 -c 'import json,sys; print(json.load(sys.stdin)["tag"])' <<<"$info")"
deb_name="$(python3 -c 'import json,sys; print(json.load(sys.stdin)["deb"])' <<<"$info")"
exe_name="$(python3 -c 'import json,sys; print(json.load(sys.stdin)["exe"])' <<<"$info")"
title="WS ${label}"
notes="$(mktemp)"
trap 'rm -f "$notes"' EXIT
python3 "$script_dir/ws-release-identity.py" --label "$label" --notes --sha "$sha" > "$notes"

windows="$(find "$asset_dir" -type f -name "$exe_name" -print -quit)"
linux="$(find "$asset_dir" -type f -name "$deb_name" -print -quit)"
if [ -z "$windows" ] || [ -z "$linux" ]; then
  echo "Release assets for ${label} are incomplete in ${asset_dir}" >&2
  find "$asset_dir" -type f -print >&2
  exit 1
fi

existing_json="$(gh release list --repo "$repo" --limit 200 --json tagName --jq '[.[].tagName]')"
plan="$(python3 "$script_dir/ws-release-identity.py" --label "$label" --plan-release <<<"$existing_json")"
make_latest="$(python3 -c 'import json,sys; print("true" if json.load(sys.stdin)["make_latest"] else "false")' <<<"$plan")"
prerelease="$(python3 -c 'import json,sys; print("true" if json.load(sys.stdin)["prerelease"] else "false")' <<<"$plan")"

move_tag_if_needed() {
  local current_type current_sha
  if ! gh api "repos/${repo}/git/ref/tags/${tag}" >/dev/null 2>&1; then
    return 0
  fi
  current_type="$(gh api "repos/${repo}/git/ref/tags/${tag}" --jq '.object.type')"
  current_sha="$(gh api "repos/${repo}/git/ref/tags/${tag}" --jq '.object.sha')"
  if [ "$current_type" = "tag" ]; then
    current_sha="$(gh api "repos/${repo}/git/tags/${current_sha}" --jq '.object.sha')"
  fi
  if [ "$current_sha" = "$sha" ]; then
    return 0
  fi
  echo "Retargeting ${tag} from ${current_sha} to ${sha}"
  if [ "$current_type" = "commit" ]; then
    gh api --method PATCH "repos/${repo}/git/refs/tags/${tag}" -f sha="$sha" -F force=true >/dev/null
  else
    gh api --method DELETE "repos/${repo}/git/refs/tags/${tag}" >/dev/null
    gh api --method POST "repos/${repo}/git/refs" -f ref="refs/tags/${tag}" -f sha="$sha" >/dev/null
  fi
}

asset_size() {
  wc -c < "$1" | tr -d ' '
}

asset_size_on_release() {
  gh release view "$tag" --repo "$repo" --json assets \
    --jq ".assets[] | select(.name==\"$1\") | .size"
}

delete_asset_if_present() {
  local name="$1" size
  size="$(asset_size_on_release "$name" || true)"
  if [ -n "$size" ]; then
    gh release delete-asset "$tag" "$name" --repo "$repo" --yes
  fi
}

upload_and_verify() {
  local file="$1" name size actual
  name="$(basename "$file")"
  size="$(asset_size "$file")"
  delete_asset_if_present "$name"
  gh release upload "$tag" --repo "$repo" "$file"
  actual="$(asset_size_on_release "$name")"
  if [ "$actual" != "$size" ]; then
    echo "Uploaded ${name} is ${actual:-missing} bytes, expected ${size}" >&2
    return 1
  fi
}

restore_previous_assets() {
  local backed
  shopt -s nullglob
  for backed in "$backup_dir"/*; do
    echo "Restoring previous asset $(basename "$backed")" >&2
    delete_asset_if_present "$(basename "$backed")"
    gh release upload "$tag" --repo "$repo" "$backed"
  done
  shopt -u nullglob
}

backup_dir="$(mktemp -d)"
stage_dir="$(mktemp -d)"
trap 'rm -rf "$notes" "$backup_dir" "$stage_dir"' EXIT

if gh release view "$tag" --repo "$repo" >/dev/null 2>&1; then
  gh release download "$tag" --repo "$repo" --pattern "$exe_name" --dir "$backup_dir" --clobber || true
  gh release download "$tag" --repo "$repo" --pattern "$deb_name" --dir "$backup_dir" --clobber || true
else
  gh release create "$tag" --repo "$repo" \
    --draft \
    --target "$sha" \
    --title "$title" \
    --notes-file "$notes"
fi

cp "$windows" "$stage_dir/${exe_name}.incoming"
cp "$linux" "$stage_dir/${deb_name}.incoming"
if ! upload_and_verify "$stage_dir/${exe_name}.incoming" \
  || ! upload_and_verify "$stage_dir/${deb_name}.incoming"; then
  delete_asset_if_present "${exe_name}.incoming" || true
  delete_asset_if_present "${deb_name}.incoming" || true
  draft="$(gh release view "$tag" --repo "$repo" --json isDraft --jq '.isDraft')"
  if [ "$draft" = "true" ] && [ -z "$(asset_size_on_release "$exe_name" || true)" ]; then
    gh release delete "$tag" --repo "$repo" --yes --cleanup-tag
  else
    echo "Staging upload failed; published assets were left in place" >&2
  fi
  exit 1
fi

if ! upload_and_verify "$windows" || ! upload_and_verify "$linux"; then
  echo "Replacement upload failed; restoring the previous assets" >&2
  delete_asset_if_present "$exe_name" || true
  delete_asset_if_present "$deb_name" || true
  restore_previous_assets
  exit 1
fi

delete_asset_if_present "${exe_name}.incoming" || true
delete_asset_if_present "${deb_name}.incoming" || true

move_tag_if_needed
gh release edit "$tag" --repo "$repo" \
  --draft=false \
  --title "$title" \
  --notes-file "$notes" \
  --latest="$make_latest" \
  --prerelease="$prerelease"

mapfile -t demote < <(python3 -c 'import json,sys; [print(tag) for tag in json.load(sys.stdin)["demote"]]' <<<"$plan")
for old_tag in "${demote[@]+"${demote[@]}"}"; do
  [ -n "$old_tag" ] || continue
  echo "Marking ${old_tag} as a pre-release so ${tag} stays current"
  gh release edit "$old_tag" --repo "$repo" --prerelease --latest=false
done

echo "Published ${tag} (latest=${make_latest}) with ${exe_name} and ${deb_name}"
