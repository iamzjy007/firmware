#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "$0")/common.sh"
archive="${1:?pass a new absolute image archive path ending .tar.gz}"
if [[ "$archive" != /* || -e "$archive" || -e "$archive.sha256" ]]; then
  echo "Archive must be an absolute new path; existing files are preserved" >&2
  exit 1
fi
umask 077
temporary="$(mktemp "$(dirname -- "$archive")/.bookstore-image.XXXXXX")"
trap 'rm -f -- "$temporary"' EXIT
docker_local image inspect "$IMAGE" >/dev/null
docker_local save "$IMAGE" | gzip -1 > "$temporary"
ln -- "$temporary" "$archive"
rm -f -- "$temporary"
(set -o noclobber; cd -- "$(dirname -- "$archive")" && sha256sum -- "$(basename -- "$archive")" > "$(basename -- "$archive").sha256")
docker_local image inspect --format 'ImageID={{.Id}} SizeBytes={{.Size}} RepoDigests={{json .RepoDigests}}' "$IMAGE"
echo "Image archive created: $archive (runtime credentials/data are not included)"
