#!/usr/bin/env bash
# Download the Linux .deb and Windows .exe from a successful
# "Build Release Candidate" run, after checking the run and the label.
#
# Writes SHA (the built commit) into the destination directory.
set -euo pipefail

run_id=""
label=""
dest=""
require_tag=0
check_only=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --run-id) run_id="$2"; shift 2 ;;
    --label) label="$2"; shift 2 ;;
    --dest) dest="$2"; shift 2 ;;
    --require-tag) require_tag=1; shift ;;
    --check-only) check_only=1; shift ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ -z "$run_id" ] || [ -z "$label" ] || [ -z "$dest" ]; then
  echo "Usage: fetch-release-assets.sh --run-id ID --label LABEL --dest DIR [--require-tag] [--check-only]" >&2
  exit 2
fi
if ! [[ "$run_id" =~ ^[0-9]+$ ]]; then
  echo "run id must be numeric" >&2
  exit 2
fi

repo="${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is required}"
if [ -z "${GH_TOKEN:-}${GITHUB_TOKEN:-}" ]; then
  echo "GH_TOKEN or GITHUB_TOKEN is required" >&2
  exit 2
fi
export GH_TOKEN="${GH_TOKEN:-$GITHUB_TOKEN}"

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
identity="$script_dir/ws-release-identity.py"
tag="$(python3 "$identity" --label "$label" --field tag)"
deb_artifact="$(python3 "$identity" --label "$label" --field deb_artifact)"
exe_artifact="$(python3 "$identity" --label "$label" --field exe_artifact)"

run_json="$(gh api "repos/${repo}/actions/runs/${run_id}")"
conclusion="$(jq -r .conclusion <<<"$run_json")"
path="$(jq -r .path <<<"$run_json")"
event="$(jq -r .event <<<"$run_json")"
branch="$(jq -r .head_branch <<<"$run_json")"
sha="$(jq -r .head_sha <<<"$run_json")"

if [ "$conclusion" != success ]; then
  echo "Run ${run_id} conclusion is ${conclusion}, expected success" >&2
  exit 1
fi
if [ "$path" != ".github/workflows/release.yml" ]; then
  echo "Run ${run_id} is ${path}, expected .github/workflows/release.yml" >&2
  exit 1
fi
if [ "$require_tag" = 1 ]; then
  if [ "$event" != push ] || [ "$branch" != "$tag" ]; then
    echo "Run ${run_id} is ${event} on ${branch}, expected a push of ${tag}" >&2
    exit 1
  fi
elif [ "$branch" != "$tag" ] && [ "$event" != workflow_dispatch ]; then
  echo "Run ${run_id} is ${event} on ${branch}, expected ${tag} or a manual dispatch" >&2
  exit 1
fi

artifact_names="$(gh api "repos/${repo}/actions/runs/${run_id}/artifacts" --jq '.artifacts[].name')"
for name in "$deb_artifact" "$exe_artifact"; do
  if ! grep -Fxq "$name" <<<"$artifact_names"; then
    echo "Run ${run_id} is missing artifact ${name}" >&2
    echo "$artifact_names" >&2
    exit 1
  fi
done

echo "Run ${run_id} built ${tag} at ${sha}"
if [ "$check_only" = 1 ]; then
  exit 0
fi

mkdir -p "$dest"
printf '%s\n' "$sha" > "$dest/SHA"
gh run download "$run_id" --repo "$repo" --name "$deb_artifact" --dir "$dest"
gh run download "$run_id" --repo "$repo" --name "$exe_artifact" --dir "$dest"

deb_file="$(python3 "$identity" --label "$label" --field deb)"
exe_file="$(python3 "$identity" --label "$label" --field exe)"
for name in "$deb_file" "$exe_file"; do
  found="$(find "$dest" -type f -name "$name" -print -quit)"
  if [ -z "$found" ] || [ ! -s "$found" ]; then
    echo "Downloaded asset is missing or empty: ${name}" >&2
    find "$dest" -type f -print >&2
    exit 1
  fi
done
