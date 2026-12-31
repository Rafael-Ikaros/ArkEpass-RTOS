#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="${REPO_DIR:-/opt/arkepass/ArkEpass-RTOS}"
BRANCH="${BRANCH:-main}"
SERVICE_NAME="${SERVICE_NAME:-arkepass-hub}"
HEALTH_URL="${HEALTH_URL:-http://127.0.0.1:18080/healthz}"
LOCK_FILE="${LOCK_FILE:-/var/lock/arkepass-hub-autoupdate.lock}"
LOG_FILE="${LOG_FILE:-/var/log/arkepass-hub-autoupdate.log}"
COMPOSE_FILE="${COMPOSE_FILE:-}"

MAX_LOG_BYTES=$((2 * 1024 * 1024))
FORCE=0
DRY_RUN=0

usage() {
  cat <<'EOF'
Usage: auto-update-hub.sh [--force] [--dry-run]

Environment variables (optional):
  REPO_DIR      Git checkout path (default: /opt/arkepass/ArkEpass-RTOS)
  BRANCH        Git branch to track (default: main)
  SERVICE_NAME  Docker Compose service name (default: arkepass-hub)
  HEALTH_URL    Health endpoint URL (default: http://127.0.0.1:18080/healthz)
  LOCK_FILE     flock lock file path (default: /var/lock/arkepass-hub-autoupdate.lock)
  LOG_FILE      Log file path (default: /var/log/arkepass-hub-autoupdate.log)
  COMPOSE_FILE  Optional docker compose filename under deploy/mirror/
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --force)
      FORCE=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

rotate_log_if_needed() {
  [[ -n "$LOG_FILE" ]] || return 0
  if [[ -f "$LOG_FILE" ]]; then
    local sz=0
    sz="$(wc -c < "$LOG_FILE" 2>/dev/null || echo 0)"
    if [[ "$sz" -gt "$MAX_LOG_BYTES" ]]; then
      mv -f "$LOG_FILE" "${LOG_FILE}.1" || true
    fi
  fi
}

log() {
  local level="${2:-INFO}"
  local ts
  ts="$(date '+%Y-%m-%d %H:%M:%S')"
  local line="[$ts] [$level] $1"
  printf '%s\n' "$line"
  if [[ -n "$LOG_FILE" ]]; then
    mkdir -p "$(dirname "$LOG_FILE")" 2>/dev/null || true
    rotate_log_if_needed
    printf '%s\n' "$line" >> "$LOG_FILE" 2>/dev/null || true
  fi
}

check_health() {
  local timeout_sec="${1:-30}"
  local i=0
  while [[ "$i" -lt "$timeout_sec" ]]; do
    local resp=""
    if resp="$(curl -sS --max-time 3 -w '\n%{http_code}' "$HEALTH_URL" 2>/dev/null)"; then
      local code="${resp##*$'\n'}"
      local body="${resp%$'\n'*}"
      if [[ "$code" == "200" && "$body" == *"arkepass-hub"* ]]; then
        return 0
      fi
    fi
    sleep 1
    i=$((i + 1))
  done
  return 1
}

resolve_compose_args() {
  COMPOSE_ARGS=()
  if [[ -n "$COMPOSE_FILE" ]]; then
    COMPOSE_ARGS=(-f "$COMPOSE_FILE")
    return 0
  fi
  if [[ -f "docker-compose.yml" || -f "compose.yml" || -f "docker-compose.yaml" || -f "compose.yaml" ]]; then
    return 0
  fi
  if [[ -f "docker-compose.server-a.1panel.yml" ]]; then
    COMPOSE_ARGS=(-f "docker-compose.server-a.1panel.yml")
    return 0
  fi
  if [[ -f "docker-compose.server-a.yml" ]]; then
    COMPOSE_ARGS=(-f "docker-compose.server-a.yml")
    return 0
  fi
}

mkdir -p "$(dirname "$LOCK_FILE")" 2>/dev/null || true
exec 9>"$LOCK_FILE"
if ! flock -n 9; then
  log "Another auto-update-hub instance is already running ($LOCK_FILE); exiting."
  exit 0
fi

if [[ ! -d "$REPO_DIR/.git" ]]; then
  log "Git repository not found at $REPO_DIR" "ERROR"
  exit 1
fi

MIRROR_DIR="$REPO_DIR/deploy/mirror"
if [[ ! -d "$MIRROR_DIR" ]]; then
  log "Mirror directory not found at $MIRROR_DIR" "ERROR"
  exit 1
fi

DIRTY_OUT="$(git -C "$REPO_DIR" status --porcelain --untracked-files=no --ignore-submodules=dirty)"
if [[ -n "$DIRTY_OUT" ]]; then
  log "Working tree in $REPO_DIR has uncommitted changes; refusing to overwrite and exiting safely." "WARN"
  exit 0
fi

if ! git -C "$REPO_DIR" fetch origin "$BRANCH" --quiet; then
  log "git fetch origin $BRANCH failed." "ERROR"
  exit 1
fi

LOCAL_SHA="$(git -C "$REPO_DIR" rev-parse HEAD)"
REMOTE_SHA="$(git -C "$REPO_DIR" rev-parse "origin/$BRANCH")"

if [[ "$LOCAL_SHA" == "$REMOTE_SHA" && "$FORCE" -eq 0 ]]; then
  exit 0
fi

MIRROR_DIFF="$(git -C "$REPO_DIR" diff --name-only "${LOCAL_SHA}..${REMOTE_SHA}" -- deploy/mirror/)"
if [[ -z "$MIRROR_DIFF" && "$FORCE" -eq 0 ]]; then
  if [[ "$DRY_RUN" -eq 1 ]]; then
    log "[DRY-RUN] No changes under deploy/mirror/ ($LOCAL_SHA -> $REMOTE_SHA). Would fast-forward source only without rebuilding $SERVICE_NAME."
    exit 0
  fi
  if ! git -C "$REPO_DIR" pull --ff-only origin "$BRANCH" >/dev/null; then
    log "git pull --ff-only origin $BRANCH failed." "ERROR"
    exit 1
  fi
  log "Synced source ($LOCAL_SHA -> $REMOTE_SHA) with no changes under deploy/mirror/; skipped container rebuild."
  exit 0
fi

cd "$MIRROR_DIR"
resolve_compose_args

if [[ "$DRY_RUN" -eq 1 ]]; then
  log "[DRY-RUN] Update needed ($LOCAL_SHA -> $REMOTE_SHA, force=$FORCE, compose_args='${COMPOSE_ARGS[*]:-<default>}')."
  log "[DRY-RUN] 1. git -C $REPO_DIR pull --ff-only origin $BRANCH"
  log "[DRY-RUN] 2. docker compose ${COMPOSE_ARGS[*]:-} build $SERVICE_NAME"
  log "[DRY-RUN] 3. docker compose ${COMPOSE_ARGS[*]:-} up -d --no-deps $SERVICE_NAME"
  log "[DRY-RUN] 4. Poll $HEALTH_URL (up to 30s) and rollback to $LOCAL_SHA on failure."
  exit 0
fi

PREV_SHA="$LOCAL_SHA"
log "Starting $SERVICE_NAME update ($PREV_SHA -> $REMOTE_SHA, force=$FORCE, compose_args='${COMPOSE_ARGS[*]:-<default>}')."

if ! git -C "$REPO_DIR" pull --ff-only origin "$BRANCH"; then
  log "git pull --ff-only origin $BRANCH failed; live container untouched." "ERROR"
  exit 1
fi

log "Building Docker image for $SERVICE_NAME..."
if ! docker compose ${COMPOSE_ARGS[@]+"${COMPOSE_ARGS[@]}"} build "$SERVICE_NAME"; then
  log "docker compose build $SERVICE_NAME failed; reverting git to $PREV_SHA and leaving live container untouched." "ERROR"
  git -C "$REPO_DIR" reset --hard "$PREV_SHA" >/dev/null 2>&1 || true
  exit 1
fi

log "Recreating container $SERVICE_NAME..."
UP_OK=1
if ! docker compose ${COMPOSE_ARGS[@]+"${COMPOSE_ARGS[@]}"} up -d --no-deps "$SERVICE_NAME"; then
  UP_OK=0
  log "docker compose up -d --no-deps $SERVICE_NAME failed." "ERROR"
fi

if [[ "$UP_OK" -eq 1 ]] && check_health 30; then
  log "Update succeeded ($PREV_SHA -> $REMOTE_SHA); health check passed at $HEALTH_URL."
  exit 0
fi

log "Health check failed at $HEALTH_URL (up_ok=$UP_OK). Rolling back $SERVICE_NAME to $PREV_SHA..." "ERROR"
git -C "$REPO_DIR" reset --hard "$PREV_SHA" >/dev/null 2>&1 || true
if docker compose ${COMPOSE_ARGS[@]+"${COMPOSE_ARGS[@]}"} build "$SERVICE_NAME" && docker compose ${COMPOSE_ARGS[@]+"${COMPOSE_ARGS[@]}"} up -d --no-deps "$SERVICE_NAME"; then
  if check_health 30; then
    log "Rollback completed: $SERVICE_NAME restored to $PREV_SHA and $HEALTH_URL is healthy." "WARN"
  else
    log "Rollback restarted $SERVICE_NAME at $PREV_SHA, but $HEALTH_URL did not pass within 30s!" "ERROR"
  fi
else
  log "Rollback build/up failed for $SERVICE_NAME at $PREV_SHA!" "ERROR"
fi

exit 1
