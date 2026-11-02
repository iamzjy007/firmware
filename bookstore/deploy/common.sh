#!/usr/bin/env bash
set -euo pipefail
DEPLOY_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BOOKSTORE_ENV_FILE="${BOOKSTORE_ENV_FILE:-$DEPLOY_DIR/.env}"
if [[ ! -f "$BOOKSTORE_ENV_FILE" ]]; then
  echo "Missing private config. Run deploy/init-config.py first." >&2
  exit 1
fi
BOOKSTORE_ENV_FILE="$(realpath -- "$BOOKSTORE_ENV_FILE")"
export BOOKSTORE_ENV_FILE
if [[ "$(stat -c '%a' "$BOOKSTORE_ENV_FILE")" != 600 ]]; then
  echo "Configuration must have mode 600: $BOOKSTORE_ENV_FILE" >&2
  exit 1
fi
config_value() { python3 "$DEPLOY_DIR/read-config.py" "$BOOKSTORE_ENV_FILE" "$1"; }
docker_local() {
  env -u DOCKER_HOST -u DOCKER_CONTEXT -u DOCKER_TLS -u DOCKER_TLS_VERIFY -u DOCKER_CERT_PATH \
    docker --host=unix:///var/run/docker.sock "$@"
}
compose() {
  local flags=(-f "$DEPLOY_DIR/compose.yml")
  if [[ -n "${BOOKSTORE_PROXY_COMPOSE:-}" ]]; then flags+=(-f "$DEPLOY_DIR/compose.proxy-network.yml"); fi
  docker_local compose --project-name "${BOOKSTORE_PROJECT_NAME:-epdiy-bookstore}" --env-file "$BOOKSTORE_ENV_FILE" "${flags[@]}" "$@"
}
DATA_DIR="$(config_value BOOKSTORE_DATA_DIR)"
IMAGE="$(config_value BOOKSTORE_IMAGE)"
if [[ "$DATA_DIR" != /* || "$DATA_DIR" == / || "$DATA_DIR" == /opt || "$DATA_DIR" == /var || "$DATA_DIR" == /home ]]; then
  echo "Refusing unsafe application data directory" >&2
  exit 1
fi
