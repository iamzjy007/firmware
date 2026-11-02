#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "$0")/common.sh"
backup_dir="${BOOKSTORE_BACKUP_DIR:-$(dirname -- "$DATA_DIR")/backups}"
mkdir -p -- "$backup_dir"
chmod 700 -- "$backup_dir"
backup_file="$backup_dir/bookstore-$(date -u +%Y%m%dT%H%M%SZ)-$$.tar.gz"
# Quiet both writers: DB + private media must represent the same point in time.
running="$(compose ps --services --status running)"
restart_services=()
while IFS= read -r service; do
  case "$service" in web|worker) restart_services+=("$service");; esac
done <<< "$running"
backup_container=""
temporary="$(mktemp "$backup_dir/.bookstore-backup.XXXXXX")"
chmod 600 "$temporary"
resume() {
  if [[ -n "$backup_container" ]]; then docker_local rm -f "$backup_container" >/dev/null || true; fi
  rm -f -- "$temporary"
  if [[ "${BOOKSTORE_NO_RESUME:-0}" != 1 ]] && (( ${#restart_services[@]} )); then
    # Start existing containers; never recreate using a newly edited image tag.
    compose start "${restart_services[@]}"
  fi
}
trap resume EXIT
compose stop -t 90 web worker
# Run the helper in the same image: works with user-namespace/rootless UID
# mappings, and does not require host Python to read UID-10001 private files.
# The helper has no network and only these three explicit host mounts.
backup_container="$(docker_local create --network none --read-only --user 0:0 \
  --cap-drop ALL --cap-add DAC_OVERRIDE --security-opt no-new-privileges \
  --memory 128m --cpus 0.5 --tmpfs /tmp:size=16m,mode=1777 \
  --mount "type=bind,src=$DATA_DIR,dst=/input/data,readonly" \
  --mount "type=bind,src=$BOOKSTORE_ENV_FILE,dst=/input/runtime.env,readonly" \
  --mount "type=bind,src=$(realpath -- "$backup_dir"),dst=/export" \
  --entrypoint python "$IMAGE" /app/deploy/backup.py \
  --data /input/data --config /input/runtime.env --image "$IMAGE" \
  --output "/export/$(basename -- "$backup_file")")"
docker_local start -a "$backup_container"
if [[ "$(docker_local inspect --format '{{.State.ExitCode}}' "$backup_container")" != 0 ]]; then
  echo "Backup container failed" >&2
  exit 1
fi
# docker cp (without -a) gives the invoking host user ownership. This keeps
# mode-600 backups readable even with daemon user-namespace mappings.
docker_local cp "$backup_container:/export/$(basename -- "$backup_file")" "$temporary"
mv -f -- "$temporary" "$backup_file"
rm -f -- "$backup_file.sha256"
(cd -- "$backup_dir" && sha256sum -- "$(basename -- "$backup_file")" > "$(basename -- "$backup_file").sha256")
chmod 600 "$backup_file" "$backup_file.sha256"
echo "Private backup available: $backup_file"
