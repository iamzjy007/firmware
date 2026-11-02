#!/usr/bin/env bash
# Never installs nginx, changes an existing vhost, or opens a firewall.
set -euo pipefail
source "$(dirname -- "$0")/common.sh"
case "${1:-help}" in
  build)
    compose build --pull web
    ;;
  prepare)
    if [[ -L "$DATA_DIR" ]]; then echo "Data directory cannot be a symlink" >&2; exit 1; fi
    if [[ ! -d "$DATA_DIR" ]]; then
      if [[ "$(id -u)" == 0 ]]; then install -d -o 10001 -g 10001 -m 0700 "$DATA_DIR"
      else echo "Create $DATA_DIR for UID/GID 10001 before deployment" >&2; exit 1; fi
    fi
    docker_local run --rm --network none --user 10001:10001 --mount "type=bind,src=$DATA_DIR,dst=/data" \
      --entrypoint python "$IMAGE" -c 'import os; assert os.access("/data", os.W_OK), "UID 10001 cannot write data"'
    ;;
  up)
    docker_local image inspect "$IMAGE" >/dev/null
    bash "$DEPLOY_DIR/deploy.sh" prepare
    # Back up the old schema/media/config before any migration changes it.
    # Ask inside the container UID namespace. A host-side -f test can silently
    # report "absent" for a private user-namespace directory it cannot traverse.
    if docker_local run --rm --network none --read-only --user 10001:10001 \
      --mount "type=bind,src=$DATA_DIR,dst=/data,readonly" --entrypoint python "$IMAGE" \
      -c 'import os,sys
try: os.stat("/data/db.sqlite3")
except FileNotFoundError: sys.exit(3)'; then
      BOOKSTORE_NO_RESUME=1 bash "$DEPLOY_DIR/backup.sh"
    else
      database_state=$?
      if [[ "$database_state" != 3 ]]; then echo "Cannot inspect database; refusing to skip backup" >&2; exit 1; fi
    fi
    compose stop -t 90 web worker
    compose run --rm --no-deps web python manage.py migrate --noinput
    compose run --rm --no-deps web python manage.py collectstatic --noinput
    compose run --rm --no-deps web python manage.py prune_data
    compose up -d --no-build web worker
    ready=0
    for attempt in $(seq 1 30); do
      if compose exec -T web python /app/deploy/healthcheck.py >/dev/null 2>&1; then ready=1; break; fi
      sleep 2
    done
    if [[ "$ready" != 1 ]]; then echo "Startup readiness failed; inspect logs, keep the pre-migration backup" >&2; exit 1; fi
    deployed_id="$(docker_local image inspect --format '{{.Id}}' "$IMAGE")"
    compose exec -T web python -c 'from pathlib import Path; import sys; Path("/data/deployed-image.txt").write_text(sys.argv[1]+"\n")' "$deployed_id"
    compose ps
    ;;
  check)
    compose exec -T web python /app/deploy/healthcheck.py
    compose ps
    ;;
  status) compose ps ;;
  logs) compose logs --tail 80 web worker ;;
  stop) compose stop -t 90 web worker ;;
  *) echo "Usage: BOOKSTORE_ENV_FILE=/private/runtime.env bash deploy/deploy.sh {build|prepare|up|check|status|logs|stop}" ;;
esac
