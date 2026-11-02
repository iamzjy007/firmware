#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "$0")/common.sh"
admin_file="${1:?pass a private 0600 admin environment file path}"
if [[ ! -f "$admin_file" || "$(stat -c '%a' "$admin_file")" != 600 ]]; then
  echo "Admin environment must be a regular mode-600 file" >&2
  exit 1
fi
# Neither credential values nor the file contents are printed or placed in argv.
docker_local run --rm --network none --read-only --tmpfs /tmp:size=32m,mode=1777 \
  --user 10001:10001 --cap-drop ALL --security-opt no-new-privileges \
  --env-file "$BOOKSTORE_ENV_FILE" --env-file "$admin_file" -e BOOKSTORE_DATA_DIR=/data \
  --mount "type=bind,src=$DATA_DIR,dst=/data" "$IMAGE" python manage.py init_admin
