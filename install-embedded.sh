#!/usr/bin/env bash
# install-embedded.sh — Standard Linux CLI installer for aimee-embedded.
#
# Installs the lightweight embedded subset of the Aimee server container onto
# Linux hosts (or stages it into a package rootfs via --stage-dir) and hooks it
# up to a full-fat Aimee authority or local appliance mTLS authority.
#
# Designed for both standalone Linux CLI users and tight SmoothLLM integration
# (--smoothllm, --non-interactive, --json, --invitation-stdin, zero secrets in
# argv/env/SQLite).
set -euo pipefail

SCRIPT_NAME="$(basename "$0")"
SCRIPT_PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Embedded subset definition: explicitly excludes full-fat container tools
# (code-server, aimee-wfe, aimee-delegate-egress, aimee-forwarder, aimee-kb*,
# ast-grep, gh, node/npm, tmux, workflows, roundtables).
EMBEDDED_EXCLUDED_MODULES=(
  "roundtable"
  "kb-synthesis"
  "control-web"
  "kb"
  "workflows"
)
EMBEDDED_EXCLUDED_BINS=(
  "code-server"
  "aimee-wfe"
  "aimee-delegate-egress"
  "aimee-forwarder"
  "aimee-kb"
  "aimee-kb-resolver"
  "aimee-kb-worm"
  "aimee-kb-role-runtime"
  "ast-grep"
  "gh"
)

# Defaults
ACTION="install"
SMOOTHLLM_MODE=0
NON_INTERACTIVE=0
JSON_OUT=0
DRY_RUN=0
NO_START=0
NO_SYSTEMD=0
NO_LDCONFIG=0
SKIP_POSTGRES=0
SETUP_LOCAL_POSTGRES=1
AUTO_CONFIGURE=1
AUTO_ENROLL=1
AUTO_PROBE=1
CONFIGURE_NATIVE=1
PURGE=0

SOURCE_MODE="source" # source | tarball | image
IMAGE_REF="${AIMEE_EMBEDDED_IMAGE:-ghcr.io/rakuensoftware/aimee:latest}"
TARBALL_SRC=""
TARBALL_SHA256=""
SOURCE_DIR="${REPO_DIR}"
BUILD_DIR=""
MODULE_BUNDLE_DIR=""
MEMORY_BUNDLE_DIR=""
SPA_PATH=""
RUNTIME_WEB_BIN=""
AIMEE_NATIVE_BIN=""
STAGE_DIR=""

PREFIX="/usr/local"
SERVICE_NAME="aimee-embedded"
ENV_FILE="/etc/default/aimee-embedded"
AIMEE_HOME_DIR="/var/lib/aimee"
AIMEE_USER="aimee"
WEB_BIND="127.0.0.1:8444"
WEB_BASE_PATH="/aimee-app"
WEB_NO_TLS=1
API_PORT=8743
STORE_URL=""
UPSTREAM_URL=""
KB_URL=""
TRUSTED_PROXY_SECRET_FILE=""
TRUSTED_PROXY_USER_HEADER=""
TRUSTED_PROXY_ADMIN_USER=""
MEMORY_PROVISION="on"
MEMORY_ACCOUNTS=""
QDRANT_URL=""
EMBEDDER_URL=""
SYNTHESIS_ENDPOINT=""
SYNTHESIS_MODEL=""
LLM_URL=""
LLM_MODEL=""
HOOKUP_MODE="" # local | remote
PROFILE_DIR=""
PROFILE_OWNER=""
OPERATOR_USER=""
AIMEE_NATIVE_ROOT="/var/lib/aimee-native"
NATIVE_ENV_FILE="/etc/default/aimee-native"
NATIVE_SERVICE_NAME="aimee-native"
NATIVE_ENGINE=""
NATIVE_LISTEN="127.0.0.1:8001"
NATIVE_MODEL=""
NATIVE_STORE="all"
NATIVE_LIMIT_TOKENS=2048
NATIVE_BUDGET_TOKENS=16384
NATIVE_TOOLS=1
INVITATION_STDIN=0
RELOAD_SERVICE=1

# Track explicit user overrides so --smoothllm preset does not clobber explicit flags.
SET_PREFIX=0
SET_SERVICE_NAME=0
SET_ENV_FILE=0
SET_AIMEE_HOME=0
SET_WEB_BIND=0
SET_WEB_BASE_PATH=0
SET_WEB_NO_TLS=0
SET_MEMORY_PROVISION=0
SET_API_PORT=0
SET_PROFILE_DIR=0
SET_PROFILE_OWNER=0
SET_NO_LDCONFIG=0
SET_AIMEE_NATIVE_ROOT=0

usage() {
  cat <<'EOF'
Usage:
  install-embedded.sh [install|configure|hookup|status|uninstall] [options]

Subcommands:
  install     Install the native Linux aimee-embedded single binary (embedding
              both aimee-server and the full thin client over direct local UDS),
              libaimee-client.so SDK, aimee-proxy user unit, systemd units,
              local LLM auto-configuration, and direct local aimee-native wiring.
  configure   Idempotently auto-configure aimee.yaml, local LLM models.json,
              Qdrant/embedder discovery, direct local UDS permissions, and
              aimee-native wiring (zero HTTPS required on the same host).
  hookup      Optionally enroll/re-point the local thin-client mTLS profile and
              aimee-native to a remote full-fat Aimee authority (or switch back
              to direct local embedded UDS).
  status      Inspect installed aimee-embedded multicall binary, full thin
              client SDK/proxy, systemd state, local LLM models, aimee-native
              UDS/mTLS connection, and profile security.
  uninstall   Stop/disable systemd services and remove installed embedded files
              (add --purge to also remove data/config directories).

Installation source options (native Linux install — no container required):
  --from-source <dir>        Install from a local compiled Aimee source tree
                             (default when run from a repo checkout)
  --from-tarball <path|url>  Install from a prebuilt native Linux tarball
                             (produced by scripts/package-embedded-tarball.sh)
  --sha256 <hex>             Optional SHA-256 verification for --from-tarball
  --from-image <oci-ref>     Optional legacy fallback: extract from OCI image
  --build-dir <dir>          Optional CMake thin-client build dir (for --from-source)
  --module-bundle <dir>      Optional exported module bundle dir (for --from-source)
  --memory-bundle <dir>      Optional unpacked aims-memory bundle dir (for --from-source)
  --runtime-web-bin <path>   Optional compiled aimee-runtime-web binary (for --from-source)
  --spa <path>               Optional built frontend index.html (for --from-source)
  --aimee-native-bin <path>  Optional aimee-native binary to stage/configure
  --stage-dir <dir>          Stage into a package rootfs directory without mutating host

Deployment & SmoothLLM options:
  --smoothllm                Apply SmoothLLM canonical paths/users/ports preset
                             (/usr, smoothllm-aimee-server, :8444, /aimee-app,
                             /var/lib/smoothllm/aimee-client, smoothllm-aimee-native)
  --prefix <dir>             Install prefix (default: /usr/local; /usr with --smoothllm)
  --service-name <name>      Systemd service name (default: aimee-embedded)
  --env-file <path>          Non-secret systemd env file (default: /etc/default/aimee-embedded)
  --home <dir>               Aimee server state dir (default: /var/lib/aimee)
  --web-bind <host:port>     Embedded web listen address (default: 127.0.0.1:8444)
  --base-path <path>         Reverse-proxy base path (default: /aimee-app)
  --no-tls                   Serve plain HTTP on loopback for reverse proxy (default)
  --tls                      Serve HTTPS directly from aimee-runtime-web
  --api-port <port>          Local mTLS API port (default: 8743)
  --store-url <dsn>          PostgreSQL DSN for AIMEE_STORE_URL (non-secret / local socket)
  --setup-local-postgres     Provision local PostgreSQL role/database when available
  --skip-postgres            Skip PostgreSQL provisioning checks

Trusted reverse-proxy & aims-db memory options (non-secret):
  --trusted-proxy-secret-file <path>
                             0600/0640 shared secret file for loopback proxy SSO
  --trusted-proxy-user-header <name>
                             Header carrying host-authenticated user (default: X-Aimee-Forwarded-User)
  --trusted-proxy-admin-user <user>
                             Default admin account recorded on first boot (default: admin)
  --memory-provision <on|off>
                             Provision aims-db + Aimee native memory (default: on)
  --memory-accounts <csv>    Accounts whose aims-db personal memory is served
  --qdrant-url <url>         Optional Qdrant URL for dense vector projection
  --embedder-url <url>       Optional embedder HTTP(S) URL for vector retrieval
  --synthesis-endpoint <url> Optional synthesis LLM endpoint for typed facts
  --synthesis-model <model>  Optional synthesis model identifier for typed facts

Local LLM, full thin-client & aimee-native auto-configuration options:
  --llm-url <url>            Local OpenAI-compatible LLM endpoint (auto-probes :8000 if unset)
  --llm-model <model>        Override discovered local LLM model identifier
  --operator-user <user>     Also auto-enroll <user>'s ~/.config/aimee thin-client profile
  --aimee-native-root <dir>  aimee-native state directory (default: /var/lib/aimee-native)
  --native-env-file <path>   Standalone aimee-native env file (default: /etc/default/aimee-native)
  --native-engine <engine>   Engine subcommand (radiance|llamacpp|sglang|mlx|strata|basalt)
  --native-listen <h:p>      aimee-native bridge listen address (default: 127.0.0.1:8001)
  --native-model <model>     aimee-native served model alias (defaults to discovered LLM model)
  --native-store <scope>     Memory store scope: all, user, or kb (default: all)
  --native-limit-tokens <n>  Native memory token limit (default: 2048)
  --native-budget-tokens <n> Combined native slot budget (default: 16384)
  --no-native-tools          Disable --native-tools in standalone aimee-native config
  --no-aimee-native          Skip automatic aimee-native configuration
  --no-auto-configure        Skip automatic aimee.yaml / models.json / service discovery
  --no-auto-enroll           Skip automatic local thin-client UDS mTLS enrollment
  --no-probe                 Disable live loopback probing of LLM/Qdrant/embedder endpoints

Hookup / enrollment options (zero secrets in argv or env files):
  --mode <local|remote>      Authority mode for hookup
  --upstream-url <url>       Parent full-fat Aimee https://<host>:<port> URL
  --endpoint <url>           Alias for --upstream-url
  --kb-url <url>             Optional shared Aimee KB URL
  --profile-dir <dir>        mTLS client profile directory
  --profile-owner <u[:g]>    Owner for mTLS client profile directory/files
  --invitation-stdin         Read single-use enrollment bearer/invitation from stdin

Execution flags:
  --non-interactive, --yes   Never prompt
  --json                     Emit machine-readable JSON result on stdout
  --dry-run, --plan-only     Print planned actions without modifying host
  --no-start                 Install service unit without starting it
  --no-systemd               Skip systemd unit installation/reload
  --no-ldconfig              Do not run ldconfig or touch /etc/ld.so.conf.d
  --no-reload                Do not reload service after hookup
  --purge                    With uninstall, remove state/config directories too
  -h, --help                 Show this help
EOF
}

log_info() {
  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '[aimee-embedded] %s\n' "$*" >&2
  else
    printf '[aimee-embedded] %s\n' "$*"
  fi
}

log_err() {
  printf '[aimee-embedded] ERROR: %s\n' "$*" >&2
}

json_escape() {
  local s="${1-}"
  s="${s//\\/\\\\}"
  s="${s//\"/\\\"}"
  s="${s//$'\n'/\\n}"
  s="${s//$'\r'/\\r}"
  s="${s//$'\t'/\\t}"
  printf '%s' "$s"
}

validate_no_shell_meta() {
  local val="$1" field="$2"
  if [[ -z "$val" ]]; then
    log_err "${field} must not be empty"
    exit 2
  fi
  if [[ "$val" =~ [\;\&\|\`\$\>\<\'\"] ]] || [[ "$val" == *$'\n'* ]] || [[ "$val" == *$'\r'* ]]; then
    log_err "${field} contains forbidden characters"
    exit 2
  fi
}

validate_https_url() {
  local val="$1" field="$2"
  validate_no_shell_meta "$val" "$field"
  local re='^https://[]A-Za-z0-9._:[-]+(:[0-9]{1,5})?(/.*)?$'
  if [[ ! "$val" =~ $re ]]; then
    log_err "${field} must be a valid https:// URL (got: ${val})"
    exit 2
  fi
}

validate_http_or_https_url() {
  local val="$1" field="$2"
  validate_no_shell_meta "$val" "$field"
  local re='^https?://[]A-Za-z0-9._:[-]+(:[0-9]{1,5})?(/.*)?$'
  if [[ ! "$val" =~ $re ]]; then
    log_err "${field} must be a valid http(s):// URL (got: ${val})"
    exit 2
  fi
}

validate_service_name() {
  local val="$1"
  if [[ ! "$val" =~ ^[A-Za-z0-9][A-Za-z0-9._@-]{0,63}$ ]]; then
    log_err "invalid service name: ${val}"
    exit 2
  fi
}

validate_port() {
  local val="$1" field="$2"
  if [[ ! "$val" =~ ^[0-9]+$ ]] || (( val < 1 || val > 65535 )); then
    log_err "${field} must be an integer between 1 and 65535 (got: ${val})"
    exit 2
  fi
}

# Parse optional subcommand
if [[ $# -gt 0 ]]; then
  case "$1" in
    install|configure|hookup|status|uninstall)
      ACTION="$1"
      shift
      ;;
  esac
fi

while [[ $# -gt 0 ]]; do
  case "$1" in
    --smoothllm)
      SMOOTHLLM_MODE=1
      shift
      ;;
    --non-interactive|--yes|-y)
      NON_INTERACTIVE=1
      shift
      ;;
    --json)
      JSON_OUT=1
      shift
      ;;
    --dry-run|--plan-only)
      DRY_RUN=1
      shift
      ;;
    --no-start)
      NO_START=1
      shift
      ;;
    --no-systemd)
      NO_SYSTEMD=1
      shift
      ;;
    --no-ldconfig)
      NO_LDCONFIG=1
      SET_NO_LDCONFIG=1
      shift
      ;;
    --no-reload)
      RELOAD_SERVICE=0
      shift
      ;;
    --skip-postgres)
      SKIP_POSTGRES=1
      shift
      ;;
    --setup-local-postgres)
      SETUP_LOCAL_POSTGRES=1
      shift
      ;;
    --no-auto-configure)
      AUTO_CONFIGURE=0
      shift
      ;;
    --no-auto-enroll)
      AUTO_ENROLL=0
      shift
      ;;
    --no-probe)
      AUTO_PROBE=0
      shift
      ;;
    --no-aimee-native)
      CONFIGURE_NATIVE=0
      shift
      ;;
    --no-native-tools)
      NATIVE_TOOLS=0
      shift
      ;;
    --purge)
      PURGE=1
      shift
      ;;
    --from-image)
      SOURCE_MODE="image"
      IMAGE_REF="${2:?--from-image requires an OCI image reference}"
      shift 2
      ;;
    --from-tarball)
      SOURCE_MODE="tarball"
      TARBALL_SRC="${2:?--from-tarball requires a path or URL}"
      shift 2
      ;;
    --sha256)
      TARBALL_SHA256="${2:?--sha256 requires a hex digest}"
      shift 2
      ;;
    --from-source)
      SOURCE_MODE="source"
      SOURCE_DIR="${2:?--from-source requires a directory path}"
      shift 2
      ;;
    --build-dir)
      BUILD_DIR="${2:?--build-dir requires a directory path}"
      shift 2
      ;;
    --module-bundle)
      MODULE_BUNDLE_DIR="${2:?--module-bundle requires a directory path}"
      shift 2
      ;;
    --memory-bundle)
      MEMORY_BUNDLE_DIR="${2:?--memory-bundle requires a directory path}"
      shift 2
      ;;
    --runtime-web-bin)
      RUNTIME_WEB_BIN="${2:?--runtime-web-bin requires a file path}"
      shift 2
      ;;
    --spa)
      SPA_PATH="${2:?--spa requires a file path}"
      shift 2
      ;;
    --aimee-native-bin)
      AIMEE_NATIVE_BIN="${2:?--aimee-native-bin requires a file path}"
      shift 2
      ;;
    --aimee-native-root)
      AIMEE_NATIVE_ROOT="${2:?--aimee-native-root requires a directory path}"
      SET_AIMEE_NATIVE_ROOT=1
      shift 2
      ;;
    --native-env-file)
      NATIVE_ENV_FILE="${2:?--native-env-file requires a file path}"
      shift 2
      ;;
    --native-engine)
      NATIVE_ENGINE="${2:?--native-engine requires an engine name}"
      shift 2
      ;;
    --native-listen)
      NATIVE_LISTEN="${2:?--native-listen requires host:port}"
      shift 2
      ;;
    --native-model)
      NATIVE_MODEL="${2:?--native-model requires a model name}"
      shift 2
      ;;
    --native-store)
      NATIVE_STORE="${2:?--native-store requires all, user, or kb}"
      shift 2
      ;;
    --native-limit-tokens)
      NATIVE_LIMIT_TOKENS="${2:?--native-limit-tokens requires an integer}"
      shift 2
      ;;
    --native-budget-tokens)
      NATIVE_BUDGET_TOKENS="${2:?--native-budget-tokens requires an integer}"
      shift 2
      ;;
    --llm-url)
      LLM_URL="${2:?--llm-url requires an http(s):// URL}"
      shift 2
      ;;
    --llm-model)
      LLM_MODEL="${2:?--llm-model requires a model name}"
      shift 2
      ;;
    --operator-user)
      OPERATOR_USER="${2:?--operator-user requires a username}"
      shift 2
      ;;
    --stage-dir)
      STAGE_DIR="${2:?--stage-dir requires a directory path}"
      shift 2
      ;;
    --prefix)
      PREFIX="${2:?--prefix requires a path}"
      SET_PREFIX=1
      shift 2
      ;;
    --service-name)
      SERVICE_NAME="${2:?--service-name requires a name}"
      SET_SERVICE_NAME=1
      shift 2
      ;;
    --env-file)
      ENV_FILE="${2:?--env-file requires a path}"
      SET_ENV_FILE=1
      shift 2
      ;;
    --home)
      AIMEE_HOME_DIR="${2:?--home requires a path}"
      SET_AIMEE_HOME=1
      shift 2
      ;;
    --web-bind)
      WEB_BIND="${2:?--web-bind requires host:port}"
      SET_WEB_BIND=1
      shift 2
      ;;
    --base-path)
      WEB_BASE_PATH="${2:?--base-path requires a path}"
      SET_WEB_BASE_PATH=1
      shift 2
      ;;
    --no-tls)
      WEB_NO_TLS=1
      SET_WEB_NO_TLS=1
      shift
      ;;
    --tls)
      WEB_NO_TLS=0
      SET_WEB_NO_TLS=1
      shift
      ;;
    --api-port)
      API_PORT="${2:?--api-port requires a port}"
      SET_API_PORT=1
      shift 2
      ;;
    --store-url)
      STORE_URL="${2:?--store-url requires a DSN}"
      shift 2
      ;;
    --trusted-proxy-secret-file)
      TRUSTED_PROXY_SECRET_FILE="${2:?--trusted-proxy-secret-file requires a path}"
      shift 2
      ;;
    --trusted-proxy-user-header)
      TRUSTED_PROXY_USER_HEADER="${2:?--trusted-proxy-user-header requires a header name}"
      shift 2
      ;;
    --trusted-proxy-admin-user)
      TRUSTED_PROXY_ADMIN_USER="${2:?--trusted-proxy-admin-user requires a username}"
      shift 2
      ;;
    --memory-provision)
      MEMORY_PROVISION="${2:?--memory-provision requires on or off}"
      SET_MEMORY_PROVISION=1
      shift 2
      ;;
    --memory-accounts)
      MEMORY_ACCOUNTS="${2:?--memory-accounts requires a comma-separated list}"
      shift 2
      ;;
    --qdrant-url)
      QDRANT_URL="${2:?--qdrant-url requires a URL}"
      shift 2
      ;;
    --embedder-url)
      EMBEDDER_URL="${2:?--embedder-url requires a URL}"
      shift 2
      ;;
    --synthesis-endpoint)
      SYNTHESIS_ENDPOINT="${2:?--synthesis-endpoint requires a URL}"
      shift 2
      ;;
    --synthesis-model)
      SYNTHESIS_MODEL="${2:?--synthesis-model requires a model name}"
      shift 2
      ;;
    --mode)
      HOOKUP_MODE="${2:?--mode requires local or remote}"
      shift 2
      ;;
    --upstream-url|--endpoint)
      UPSTREAM_URL="${2:?--upstream-url requires an https:// URL}"
      shift 2
      ;;
    --kb-url)
      KB_URL="${2:?--kb-url requires a URL}"
      shift 2
      ;;
    --profile-dir)
      PROFILE_DIR="${2:?--profile-dir requires a path}"
      SET_PROFILE_DIR=1
      shift 2
      ;;
    --profile-owner)
      PROFILE_OWNER="${2:?--profile-owner requires user[:group]}"
      SET_PROFILE_OWNER=1
      shift 2
      ;;
    --invitation-stdin)
      INVITATION_STDIN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      log_err "unknown argument: $1"
      usage >&2
      exit 2
      ;;
  esac
done

# Auto-detect SmoothLLM host layout for status/hookup/configure when --smoothllm
# was not explicitly passed and no conflicting path overrides were supplied.
if [[ "${SMOOTHLLM_MODE}" == "0" && "${SET_PREFIX}" == "0" && "${SET_SERVICE_NAME}" == "0" && \
      "${SET_ENV_FILE}" == "0" && "${SET_PROFILE_DIR}" == "0" && -z "${STAGE_DIR}" ]]; then
  if [[ "${ACTION}" == "status" || "${ACTION}" == "hookup" || "${ACTION}" == "configure" ]] && \
     [[ -f /etc/default/smoothllm-aimee-server && ! -f /etc/default/aimee-embedded ]]; then
    SMOOTHLLM_MODE=1
  fi
fi

# Apply SmoothLLM preset without overriding explicit flags
if [[ "${SMOOTHLLM_MODE}" == "1" ]]; then
  [[ "${SET_PREFIX}" == "0" ]] && PREFIX="/usr"
  [[ "${SET_SERVICE_NAME}" == "0" ]] && SERVICE_NAME="smoothllm-aimee-server"
  [[ "${SET_ENV_FILE}" == "0" ]] && ENV_FILE="/etc/default/smoothllm-aimee-server"
  [[ "${SET_AIMEE_HOME}" == "0" ]] && AIMEE_HOME_DIR="/var/lib/aimee"
  [[ "${SET_WEB_BIND}" == "0" ]] && WEB_BIND="127.0.0.1:8444"
  [[ "${SET_WEB_BASE_PATH}" == "0" ]] && WEB_BASE_PATH="/aimee-app"
  [[ "${SET_WEB_NO_TLS}" == "0" ]] && WEB_NO_TLS=1
  [[ "${SET_API_PORT}" == "0" ]] && API_PORT=8743
  [[ "${SET_PROFILE_DIR}" == "0" ]] && PROFILE_DIR="/var/lib/smoothllm/aimee-client"
  [[ "${SET_PROFILE_OWNER}" == "0" ]] && PROFILE_OWNER="smoothllm-aimee-native:smoothllm-aimee-native"
  [[ "${SET_AIMEE_NATIVE_ROOT}" == "0" ]] && AIMEE_NATIVE_ROOT="/var/lib/smoothllm/aimee-native"
  [[ "${SET_NO_LDCONFIG}" == "0" ]] && NO_LDCONFIG=1
fi

if [[ -z "${PROFILE_DIR}" ]]; then
  PROFILE_DIR="${HOME:-/root}/.config/aimee"
fi

# Strip trailing slash from prefix (except root)
PREFIX="${PREFIX%/}"
[[ -z "${PREFIX}" ]] && PREFIX="/usr/local"

# Validate inputs strictly
validate_service_name "${SERVICE_NAME}"
validate_port "${API_PORT}" "api-port"
validate_no_shell_meta "${PREFIX}" "prefix"
validate_no_shell_meta "${ENV_FILE}" "env-file"
validate_no_shell_meta "${AIMEE_HOME_DIR}" "home"
validate_no_shell_meta "${WEB_BIND}" "web-bind"
validate_no_shell_meta "${PROFILE_DIR}" "profile-dir"
if [[ -n "${WEB_BASE_PATH}" && "${WEB_BASE_PATH}" != "/" ]]; then
  validate_no_shell_meta "${WEB_BASE_PATH}" "base-path"
  [[ "${WEB_BASE_PATH}" != /* ]] && WEB_BASE_PATH="/${WEB_BASE_PATH}"
  WEB_BASE_PATH="${WEB_BASE_PATH%/}"
fi
if [[ -n "${UPSTREAM_URL}" ]]; then
  validate_https_url "${UPSTREAM_URL}" "upstream-url"
fi
if [[ -n "${KB_URL}" ]]; then
  validate_http_or_https_url "${KB_URL}" "kb-url"
fi
if [[ -n "${TRUSTED_PROXY_SECRET_FILE}" ]]; then
  validate_no_shell_meta "${TRUSTED_PROXY_SECRET_FILE}" "trusted-proxy-secret-file"
fi
if [[ -n "${TRUSTED_PROXY_USER_HEADER}" ]]; then
  validate_no_shell_meta "${TRUSTED_PROXY_USER_HEADER}" "trusted-proxy-user-header"
fi
if [[ -n "${TRUSTED_PROXY_ADMIN_USER}" ]]; then
  validate_no_shell_meta "${TRUSTED_PROXY_ADMIN_USER}" "trusted-proxy-admin-user"
fi
if [[ "${MEMORY_PROVISION}" != "on" && "${MEMORY_PROVISION}" != "off" ]]; then
  log_err "--memory-provision must be 'on' or 'off'"
  exit 2
fi
if [[ -n "${MEMORY_ACCOUNTS}" ]]; then
  validate_no_shell_meta "${MEMORY_ACCOUNTS}" "memory-accounts"
fi
if [[ -n "${QDRANT_URL}" ]]; then
  validate_http_or_https_url "${QDRANT_URL}" "qdrant-url"
fi
if [[ -n "${EMBEDDER_URL}" ]]; then
  validate_http_or_https_url "${EMBEDDER_URL}" "embedder-url"
fi
if [[ -n "${SYNTHESIS_ENDPOINT}" ]]; then
  validate_http_or_https_url "${SYNTHESIS_ENDPOINT}" "synthesis-endpoint"
fi
if [[ -n "${SYNTHESIS_MODEL}" ]]; then
  validate_no_shell_meta "${SYNTHESIS_MODEL}" "synthesis-model"
fi
if [[ -n "${LLM_URL}" ]]; then
  validate_http_or_https_url "${LLM_URL}" "llm-url"
fi
if [[ -n "${LLM_MODEL}" ]]; then
  validate_no_shell_meta "${LLM_MODEL}" "llm-model"
fi
if [[ -n "${OPERATOR_USER}" ]]; then
  validate_no_shell_meta "${OPERATOR_USER}" "operator-user"
fi
validate_no_shell_meta "${AIMEE_NATIVE_ROOT}" "aimee-native-root"
validate_no_shell_meta "${NATIVE_ENV_FILE}" "native-env-file"
validate_no_shell_meta "${NATIVE_LISTEN}" "native-listen"
if [[ -n "${NATIVE_MODEL}" ]]; then
  validate_no_shell_meta "${NATIVE_MODEL}" "native-model"
fi
if [[ -n "${NATIVE_ENGINE}" ]]; then
  case "${NATIVE_ENGINE}" in
    radiance|llamacpp|sglang|mlx|strata|basalt) ;;
    *)
      log_err "--native-engine must be one of radiance, llamacpp, sglang, mlx, strata, basalt"
      exit 2
      ;;
  esac
fi
if [[ "${NATIVE_STORE}" != "all" && "${NATIVE_STORE}" != "user" && "${NATIVE_STORE}" != "kb" ]]; then
  log_err "--native-store must be all, user, or kb"
  exit 2
fi
if [[ ! "${NATIVE_LIMIT_TOKENS}" =~ ^[0-9]+$ ]] || (( NATIVE_LIMIT_TOKENS < 64 || NATIVE_LIMIT_TOKENS > 32768 )); then
  log_err "--native-limit-tokens must be an integer between 64 and 32768"
  exit 2
fi
if [[ ! "${NATIVE_BUDGET_TOKENS}" =~ ^[0-9]+$ ]] || (( NATIVE_BUDGET_TOKENS < 256 || NATIVE_BUDGET_TOKENS > 131072 )); then
  log_err "--native-budget-tokens must be an integer between 256 and 131072"
  exit 2
fi
if [[ -n "${HOOKUP_MODE}" && "${HOOKUP_MODE}" != "local" && "${HOOKUP_MODE}" != "remote" ]]; then
  log_err "--mode must be 'local' or 'remote'"
  exit 2
fi

BIN_DIR="${PREFIX}/bin"
LIB_DIR="${PREFIX}/lib"
INCLUDE_CLIENT_DIR="${PREFIX}/include/aimee-client"
PKGCONFIG_DIR="${PREFIX}/lib/pkgconfig"
SYSTEMD_USER_DIR="${PREFIX}/lib/systemd/user"
LIBEXEC_MODULES_DIR="${PREFIX}/libexec/aimee-modules"
SHARE_WEB_DIR="${PREFIX}/share/aimee-runtime-web"
SHARE_EMBEDDED_DIR="${PREFIX}/share/aimee-embedded"
SYSTEMD_DIR="/usr/lib/systemd/system"
if [[ "${PREFIX}" == "/usr/local" ]]; then
  SYSTEMD_DIR="/etc/systemd/system"
fi
UNIT_NAME="${SERVICE_NAME%.service}.service"
NATIVE_UNIT_NAME="${NATIVE_SERVICE_NAME%.service}.service"

is_excluded_module() {
  local mod="$1" item
  for item in "${EMBEDDED_EXCLUDED_MODULES[@]}"; do
    [[ "$mod" == "$item" ]] && return 0
  done
  return 1
}

require_root_if_live() {
  if [[ -z "${STAGE_DIR}" && "$(id -u)" -ne 0 ]]; then
    log_err "live Linux installation requires root (re-run with sudo, or use --stage-dir / --dry-run)"
    exit 1
  fi
}

# Filter server.modules & grants for embedded profile and rewrite executable paths
# to match the target install prefix so aimee-server's strict realpath() grant
# check passes cleanly without omitted full-fat modules (wfe, roundtable, kb).
prepare_embedded_module_grants() {
  local src_grants_dir="$1"
  local src_manifest="$2"
  local dst_root="$3"
  local target_modules_dir="$4"
  local target_bin_dir="$5"

  local dst_grants_base="${dst_root}/opt/aimee/module-grants"
  local dst_embedded_grants="${dst_grants_base}/embedded"
  local dst_embedded_manifest="${dst_grants_base}/embedded.modules"
  mkdir -p "${dst_embedded_grants}"

  # Build filtered manifest
  : > "${dst_embedded_manifest}"
  if [[ -f "${src_manifest}" ]]; then
    local mod_id mod_path mod_bin
    while IFS=$'\t ' read -r mod_id mod_path _rest; do
      [[ -n "${mod_id}" ]] || continue
      [[ "${mod_id}" == \#* ]] && continue
      if is_excluded_module "${mod_id}"; then
        continue
      fi
      mod_bin="${target_modules_dir}/aimee-module-${mod_id}"
      if [[ -x "${dst_root}${mod_bin}" ]]; then
        printf '%s\t%s\n' "${mod_id}" "${mod_bin}" >> "${dst_embedded_manifest}"
      fi
    done < "${src_manifest}"
  fi

  # Copy and rewrite grants for modules/clients whose executables exist in embedded subset
  if [[ -d "${src_grants_dir}" ]]; then
    local gfile gbase gname raw_exec rewritten_exec
    for gfile in "${src_grants_dir}"/*.grant; do
      [[ -f "${gfile}" ]] || continue
      gbase="$(basename "${gfile}")"
      gname="${gbase%.grant}"
      if is_excluded_module "${gname}"; then
        continue
      fi
      raw_exec="$(sed -n 's/^executable=//p' "${gfile}" | head -n 1)"
      if [[ -z "${raw_exec}" ]]; then
        continue
      fi
      rewritten_exec="${raw_exec}"
      case "${raw_exec}" in
        /usr/local/libexec/aimee-modules/*)
          rewritten_exec="${target_modules_dir}/${raw_exec#/usr/local/libexec/aimee-modules/}"
          ;;
        /usr/libexec/aimee-modules/*)
          rewritten_exec="${target_modules_dir}/${raw_exec#/usr/libexec/aimee-modules/}"
          ;;
        /usr/local/bin/*)
          rewritten_exec="${target_bin_dir}/${raw_exec#/usr/local/bin/}"
          ;;
        /usr/bin/*)
          rewritten_exec="${target_bin_dir}/${raw_exec#/usr/bin/}"
          ;;
      esac
      if [[ ! -x "${dst_root}${rewritten_exec}" ]]; then
        continue
      fi
      sed "s|^executable=.*$|executable=${rewritten_exec}|" "${gfile}" > "${dst_embedded_grants}/${gbase}"
      chmod 0644 "${dst_embedded_grants}/${gbase}"
    done
  fi
}

ensure_embedded_stage_dirs() {
  local dst_root="$1"
  mkdir -p \
    "${dst_root}${BIN_DIR}" \
    "${dst_root}${LIB_DIR}" \
    "${dst_root}${INCLUDE_CLIENT_DIR}" \
    "${dst_root}${PKGCONFIG_DIR}" \
    "${dst_root}${SYSTEMD_USER_DIR}" \
    "${dst_root}${LIBEXEC_MODULES_DIR}" \
    "${dst_root}${SHARE_WEB_DIR}" \
    "${dst_root}${SHARE_EMBEDDED_DIR}" \
    "${dst_root}/opt/aimee/defaults" \
    "${dst_root}/opt/aimee/module-grants" \
    "${dst_root}/etc/pam.d"
}

write_thinclient_pkgconfig() {
  local pc_path="$1"
  mkdir -p "$(dirname "${pc_path}")"
  cat > "${pc_path}" <<'EOF'
prefix=${pcfiledir}/../..
libdir=${prefix}/lib
includedir=${prefix}/include/aimee-client

Name: aimee-client
Description: Shared Aimee thinclient transport
Version: 1.0.0
Libs: -L${libdir} -laimee-client
Cflags: -I${includedir}
EOF
  chmod 0644 "${pc_path}"
}

render_proxy_user_unit() {
  local unit_path="$1"
  mkdir -p "$(dirname "${unit_path}")"
  cat > "${unit_path}" <<EOF
[Unit]
Description=Aimee Thin Client Local Model Proxy
Documentation=https://github.com/RakuenSoftware/aimee
After=network-online.target

[Service]
Type=simple
ExecStart=${BIN_DIR}/aimee proxy
Restart=on-failure
RestartSec=3

[Install]
WantedBy=default.target
EOF
  chmod 0644 "${unit_path}"
}

render_native_systemd_unit() {
  local unit_path="$1"
  local native_exec="$2"
  mkdir -p "$(dirname "${unit_path}")"
  cat > "${unit_path}" <<EOF
[Unit]
Description=Aimee Native Memory & Tool Bank Bridge
Documentation=https://github.com/RakuenSoftware/aimee
After=network-online.target ${UNIT_NAME}
Wants=${UNIT_NAME}

[Service]
Type=simple
EnvironmentFile=-${NATIVE_ENV_FILE}
ExecStart=${native_exec} \$AIMEE_NATIVE_ARGS
Restart=on-failure
RestartSec=3
TimeoutStopSec=20
KillSignal=SIGTERM
NoNewPrivileges=yes
PrivateTmp=yes

[Install]
WantedBy=multi-user.target
EOF
  chmod 0644 "${unit_path}"
}

stage_full_thinclient_extras() {
  local src_prefix="$1"
  local src_repo="$2"
  local dst_root="$3"

  # Thin-client SDK header (cli_client.h) & relocatable pkg-config descriptor
  if [[ -f "${src_prefix}/include/aimee-client/cli_client.h" ]]; then
    install -m 0644 "${src_prefix}/include/aimee-client/cli_client.h" \
      "${dst_root}${INCLUDE_CLIENT_DIR}/cli_client.h"
  elif [[ -f "${src_repo}/src/headers/cli_client.h" ]]; then
    install -m 0644 "${src_repo}/src/headers/cli_client.h" \
      "${dst_root}${INCLUDE_CLIENT_DIR}/cli_client.h"
  fi
  if [[ -f "${src_prefix}/lib/pkgconfig/aimee-client.pc" ]]; then
    install -m 0644 "${src_prefix}/lib/pkgconfig/aimee-client.pc" \
      "${dst_root}${PKGCONFIG_DIR}/aimee-client.pc"
  elif [[ -f "${dst_root}${LIB_DIR}/libaimee-client.so" || -f "${dst_root}${INCLUDE_CLIENT_DIR}/cli_client.h" ]]; then
    write_thinclient_pkgconfig "${dst_root}${PKGCONFIG_DIR}/aimee-client.pc"
  fi

  # Thin-client authenticated local model proxy systemd user service
  render_proxy_user_unit "${dst_root}${SYSTEMD_USER_DIR}/aimee-proxy.service"

  # Embedded auto-configurator helper
  if [[ -f "${src_repo}/deploy/embedded/aimee-embedded-configure.py" ]]; then
    install -m 0755 "${src_repo}/deploy/embedded/aimee-embedded-configure.py" \
      "${dst_root}${BIN_DIR}/aimee-embedded-configure"
  elif [[ -f "${src_prefix}/bin/aimee-embedded-configure" ]]; then
    install -m 0755 "${src_prefix}/bin/aimee-embedded-configure" \
      "${dst_root}${BIN_DIR}/aimee-embedded-configure"
  fi

  # Optional aimee-native binary staging (from explicit flag or bundled source/tarball)
  if [[ -n "${AIMEE_NATIVE_BIN}" ]]; then
    if [[ ! -x "${AIMEE_NATIVE_BIN}" ]]; then
      log_err "--aimee-native-bin is not executable: ${AIMEE_NATIVE_BIN}"
      exit 1
    fi
    install -m 0755 "${AIMEE_NATIVE_BIN}" "${dst_root}${BIN_DIR}/aimee-native"
  elif [[ -x "${src_prefix}/bin/aimee-native" ]]; then
    install -m 0755 "${src_prefix}/bin/aimee-native" "${dst_root}${BIN_DIR}/aimee-native"
  fi

  # Standalone aimee-native systemd unit template
  render_native_systemd_unit \
    "${dst_root}${SHARE_EMBEDDED_DIR}/${NATIVE_UNIT_NAME}" \
    "${BIN_DIR}/aimee-native"
}

stage_embedded_modules() {
  local src_modules_dir="$1"
  local dst_root="$2"
  [[ -d "${src_modules_dir}" ]] || return 0
  local mpath mbase mid dst digest
  local -A digest_target=()
  for mpath in "${src_modules_dir}"/aimee-module-*; do
    [[ -f "${mpath}" ]] || continue
    mbase="$(basename "${mpath}")"
    mid="${mbase#aimee-module-}"
    is_excluded_module "${mid}" && continue
    dst="${dst_root}${LIBEXEC_MODULES_DIR}/${mbase}"
    # Preserve multicall hardlinks across identical Go module binaries so Linux
    # shares one read-only ELF page-cache mapping across processes while keeping
    # distinct /proc/<pid>/exe paths required for module grant verification.
    digest="$(sha256sum "${mpath}" 2>/dev/null | awk '{print $1}')"
    if [[ -n "${digest}" && -n "${digest_target[${digest}]:-}" ]]; then
      ln -f "${digest_target[${digest}]}" "${dst}"
    else
      install -m 0755 "${mpath}" "${dst}"
      [[ -n "${digest}" ]] && digest_target["${digest}"]="${dst}"
    fi
  done
}

stage_embedded_payload_common() {
  local src_prefix="$1"
  local src_root="$2"
  local dst_root="$3"
  if [[ -f "${src_prefix}/share/aimee-runtime-web/index.html" ]]; then
    install -m 0644 "${src_prefix}/share/aimee-runtime-web/index.html" "${dst_root}${SHARE_WEB_DIR}/index.html"
  fi
  if [[ -f "${src_root}/opt/aimee/embedders.json" ]]; then
    install -m 0644 "${src_root}/opt/aimee/embedders.json" "${dst_root}/opt/aimee/embedders.json"
  fi
  if [[ -d "${src_root}/opt/aimee/memory" ]] && [[ -n "$(ls -A "${src_root}/opt/aimee/memory" 2>/dev/null)" ]]; then
    mkdir -p "${dst_root}/opt/aimee/memory"
    cp -a "${src_root}/opt/aimee/memory/." "${dst_root}/opt/aimee/memory/"
  fi
  if [[ -f "${src_root}/etc/pam.d/aimee" ]]; then
    install -m 0644 "${src_root}/etc/pam.d/aimee" "${dst_root}/etc/pam.d/aimee"
  fi
}

install_common_support_files() {
  local src_repo="$1"
  local dst_root="$2"

  ensure_embedded_stage_dirs "${dst_root}"

  # Entrypoints & POSIX helper libs
  local helper
  for helper in \
    runtime-web-lib.sh \
    optional-modules-lib.sh \
    startup-failure-lib.sh \
    plane-supervisor.sh \
    module-supervisor.sh; do
    if [[ -f "${src_repo}/deploy/container/${helper}" ]]; then
      install -m 0755 "${src_repo}/deploy/container/${helper}" "${dst_root}${BIN_DIR}/${helper}"
    fi
  done
  if [[ -f "${src_repo}/deploy/container/server-entrypoint.sh" ]]; then
    install -m 0755 "${src_repo}/deploy/container/server-entrypoint.sh" "${dst_root}${BIN_DIR}/aimee-server-entrypoint"
  fi
  if [[ -f "${src_repo}/deploy/container/application-health.sh" ]]; then
    install -m 0755 "${src_repo}/deploy/container/application-health.sh" "${dst_root}${BIN_DIR}/aimee-application-health"
  fi
  if [[ -f "${src_repo}/deploy/embedded/aimee-embedded-entrypoint" ]]; then
    install -m 0755 "${src_repo}/deploy/embedded/aimee-embedded-entrypoint" "${dst_root}${BIN_DIR}/aimee-embedded-entrypoint"
  fi
  if [[ -f "${src_repo}/deploy/embedded/aimee-embedded-configure.py" ]]; then
    install -m 0755 "${src_repo}/deploy/embedded/aimee-embedded-configure.py" "${dst_root}${BIN_DIR}/aimee-embedded-configure"
  fi
  if [[ -f "${src_repo}/deploy/container/memory-provision.py" ]]; then
    install -m 0755 "${src_repo}/deploy/container/memory-provision.py" "${dst_root}${BIN_DIR}/aimee-memory-provision"
  fi
  if [[ -f "${src_repo}/deploy/container/memory-account-activate.py" ]]; then
    install -m 0755 "${src_repo}/deploy/container/memory-account-activate.py" "${dst_root}${BIN_DIR}/aimee-memory-activate-account"
  fi
  if [[ -f "${src_repo}/deploy/container/aimee-server.yaml" ]]; then
    install -m 0644 "${src_repo}/deploy/container/aimee-server.yaml" "${dst_root}/opt/aimee/defaults/aimee.yaml"
  fi
  if [[ -f "${src_repo}/scripts/embedders.json" ]]; then
    install -m 0644 "${src_repo}/scripts/embedders.json" "${dst_root}/opt/aimee/embedders.json"
  fi
  if [[ -f "${src_repo}/deploy/container/pam.d-aimee" ]]; then
    install -m 0644 "${src_repo}/deploy/container/pam.d-aimee" "${dst_root}/etc/pam.d/aimee"
  fi

  # Install self as aimee-embedded-install so host control planes (e.g. SmoothLLM hostctl)
  # can invoke `aimee-embedded-install hookup` / `status` directly.
  if [[ -f "${src_repo}/install-embedded.sh" ]]; then
    install -m 0755 "${src_repo}/install-embedded.sh" "${dst_root}${BIN_DIR}/aimee-embedded-install"
  elif [[ -f "${SCRIPT_PATH}" ]]; then
    install -m 0755 "${SCRIPT_PATH}" "${dst_root}${BIN_DIR}/aimee-embedded-install"
  fi
}

_CLEANUP_DIR=""
_CLEANUP_FILE=""
_CLEANUP_CID=""
_CLEANUP_ENGINE=""

_cleanup_temp() {
  if [[ -n "${_CLEANUP_CID:-}" && -n "${_CLEANUP_ENGINE:-}" ]]; then
    "${_CLEANUP_ENGINE}" rm -f "${_CLEANUP_CID}" >/dev/null 2>&1 || true
    _CLEANUP_CID=""
    _CLEANUP_ENGINE=""
  fi
  if [[ -n "${_CLEANUP_DIR:-}" ]]; then
    rm -rf "${_CLEANUP_DIR}"
    _CLEANUP_DIR=""
  fi
  if [[ -n "${_CLEANUP_FILE:-}" ]]; then
    rm -f "${_CLEANUP_FILE}"
    _CLEANUP_FILE=""
  fi
}
trap _cleanup_temp EXIT

extract_from_oci_image() {
  local image="$1"
  local dst_root="$2"

  local engine=""
  if command -v docker >/dev/null 2>&1; then
    engine="docker"
  elif command -v podman >/dev/null 2>&1; then
    engine="podman"
  else
    log_err "neither docker nor podman is available to extract ${image}; use --from-tarball or --from-source"
    exit 1
  fi

  local tmp_extract cid
  tmp_extract="$(mktemp -d)"
  _CLEANUP_DIR="${tmp_extract}"
  _CLEANUP_ENGINE="${engine}"

  log_info "pulling/creating temporary container from ${image} via ${engine}..."
  cid="$("${engine}" create "${image}")"
  _CLEANUP_CID="${cid}"

  mkdir -p "${tmp_extract}/usr/local/bin" "${tmp_extract}/usr/local/lib/pkgconfig" \
    "${tmp_extract}/usr/local/lib/systemd/user" "${tmp_extract}/usr/local/include/aimee-client" \
    "${tmp_extract}/usr/local/libexec" "${tmp_extract}/usr/local/share" \
    "${tmp_extract}/opt/aimee" "${tmp_extract}/etc/pam.d"

  # Copy ONLY the embedded subset from the image
  local item
  for item in \
    /usr/local/bin/aimee-embedded \
    /usr/local/bin/aimee \
    /usr/local/bin/aimee-server \
    /usr/local/bin/aimee-runtime-web \
    /usr/local/bin/aimee-server-entrypoint \
    /usr/local/bin/aimee-embedded-entrypoint \
    /usr/local/bin/aimee-embedded-configure \
    /usr/local/bin/aimee-native \
    /usr/local/bin/aimee-application-health \
    /usr/local/bin/aimee-memory-provision \
    /usr/local/bin/aimee-memory-activate-account \
    /usr/local/bin/runtime-web-lib.sh \
    /usr/local/bin/optional-modules-lib.sh \
    /usr/local/bin/startup-failure-lib.sh \
    /usr/local/bin/plane-supervisor.sh \
    /usr/local/bin/module-supervisor.sh \
    /usr/local/lib/libaimee-client.so \
    /usr/local/lib/libsqlite3.so.0 \
    /usr/local/lib/pkgconfig/aimee-client.pc \
    /usr/local/lib/systemd/user/aimee-proxy.service \
    /usr/local/include/aimee-client/cli_client.h \
    /usr/local/share/aimee-runtime-web \
    /usr/local/share/aimee-embedded \
    /usr/local/libexec/aimee-modules \
    /opt/aimee/module-grants \
    /opt/aimee/defaults/aimee.yaml \
    /opt/aimee/embedders.json \
    /opt/aimee/memory \
    /etc/pam.d/aimee; do
    "${engine}" cp "${cid}:${item}" "${tmp_extract}${item}" >/dev/null 2>&1 || true
  done

  ensure_embedded_stage_dirs "${dst_root}"

  # Core binaries (prefer single multicall aimee-embedded when shipped in image)
  if [[ -f "${tmp_extract}/usr/local/bin/aimee-embedded" ]]; then
    install -m 0755 "${tmp_extract}/usr/local/bin/aimee-embedded" "${dst_root}${BIN_DIR}/aimee-embedded"
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee"
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee-server"
    if [[ ! -f "${tmp_extract}/usr/local/bin/aimee-runtime-web" ]]; then
      log_err "image ${image} is missing required embedded binary /usr/local/bin/aimee-runtime-web"
      exit 1
    fi
    install -m 0755 "${tmp_extract}/usr/local/bin/aimee-runtime-web" "${dst_root}${BIN_DIR}/aimee-runtime-web"
  else
    local req_bin
    for req_bin in aimee aimee-server aimee-runtime-web; do
      if [[ ! -f "${tmp_extract}/usr/local/bin/${req_bin}" ]]; then
        log_err "image ${image} is missing required embedded binary /usr/local/bin/${req_bin}"
        exit 1
      fi
      install -m 0755 "${tmp_extract}/usr/local/bin/${req_bin}" "${dst_root}${BIN_DIR}/${req_bin}"
    done
  fi

  # Helper scripts from image (overridden by local repo embedded entrypoint if present)
  for item in \
    aimee-server-entrypoint \
    aimee-application-health \
    aimee-memory-provision \
    aimee-memory-activate-account \
    runtime-web-lib.sh \
    optional-modules-lib.sh \
    startup-failure-lib.sh \
    plane-supervisor.sh \
    module-supervisor.sh; do
    if [[ -f "${tmp_extract}/usr/local/bin/${item}" ]]; then
      install -m 0755 "${tmp_extract}/usr/local/bin/${item}" "${dst_root}${BIN_DIR}/${item}"
    fi
  done

  if [[ -f "${REPO_DIR}/deploy/embedded/aimee-embedded-entrypoint" ]]; then
    install -m 0755 "${REPO_DIR}/deploy/embedded/aimee-embedded-entrypoint" "${dst_root}${BIN_DIR}/aimee-embedded-entrypoint"
  elif [[ -f "${tmp_extract}/usr/local/bin/aimee-embedded-entrypoint" ]]; then
    install -m 0755 "${tmp_extract}/usr/local/bin/aimee-embedded-entrypoint" "${dst_root}${BIN_DIR}/aimee-embedded-entrypoint"
  fi
  install -m 0755 "${SCRIPT_PATH}" "${dst_root}${BIN_DIR}/aimee-embedded-install"

  # Shared libraries (keep audit libsqlite3 isolated in <prefix>/lib/aimee when NO_LDCONFIG=1)
  if [[ -f "${tmp_extract}/usr/local/lib/libaimee-client.so" ]]; then
    install -m 0755 "${tmp_extract}/usr/local/lib/libaimee-client.so" "${dst_root}${LIB_DIR}/libaimee-client.so"
  fi
  if [[ -f "${tmp_extract}/usr/local/lib/libsqlite3.so.0" ]]; then
    mkdir -p "${dst_root}${LIB_DIR}/aimee"
    install -m 0755 "${tmp_extract}/usr/local/lib/libsqlite3.so.0" "${dst_root}${LIB_DIR}/aimee/libsqlite3.so.0"
  fi

  # SPA, required Go modules, optional memory bundle, full thin-client SDK & defaults
  stage_embedded_modules "${tmp_extract}/usr/local/libexec/aimee-modules" "${dst_root}"
  if [[ -f "${tmp_extract}/opt/aimee/defaults/aimee.yaml" ]]; then
    install -m 0644 "${tmp_extract}/opt/aimee/defaults/aimee.yaml" "${dst_root}/opt/aimee/defaults/aimee.yaml"
  fi
  stage_embedded_payload_common "${tmp_extract}/usr/local" "${tmp_extract}" "${dst_root}"
  stage_full_thinclient_extras "${tmp_extract}/usr/local" "${REPO_DIR}" "${dst_root}"

  prepare_embedded_module_grants \
    "${tmp_extract}/opt/aimee/module-grants/server" \
    "${tmp_extract}/opt/aimee/module-grants/server.modules" \
    "${dst_root}" \
    "${LIBEXEC_MODULES_DIR}" \
    "${BIN_DIR}"

  _cleanup_temp
}

extract_from_tarball() {
  local src="$1"
  local dst_root="$2"
  local tmp_tar tmp_unpack
  tmp_unpack="$(mktemp -d)"
  _CLEANUP_DIR="${tmp_unpack}"
  tmp_tar=""

  local archive="${src}"
  if [[ "${src}" =~ ^https?:// ]]; then
    tmp_tar="$(mktemp)"
    _CLEANUP_FILE="${tmp_tar}"
    log_info "downloading embedded tarball from ${src}..."
    curl -fsSL --retry 3 --connect-timeout 20 "${src}" -o "${tmp_tar}"
    archive="${tmp_tar}"
  elif [[ ! -f "${src}" ]]; then
    log_err "tarball not found: ${src}"
    exit 1
  fi

  if [[ -n "${TARBALL_SHA256}" ]]; then
    printf '%s  %s\n' "${TARBALL_SHA256}" "${archive}" | sha256sum -c - >/dev/null
  fi

  tar -xzf "${archive}" -C "${tmp_unpack}"

  # Copy payload trees, relocating /usr/local or /usr to requested PREFIX
  local src_prefix=""
  if [[ -d "${tmp_unpack}/usr/local/bin" ]]; then
    src_prefix="${tmp_unpack}/usr/local"
  elif [[ -d "${tmp_unpack}/usr/bin" ]]; then
    src_prefix="${tmp_unpack}/usr"
  else
    log_err "tarball ${src} does not contain a valid embedded /usr or /usr/local tree"
    exit 1
  fi

  ensure_embedded_stage_dirs "${dst_root}"

  local f base
  for f in "${src_prefix}/bin/"*; do
    [[ -e "$f" || -L "$f" ]] || continue
    base="$(basename "$f")"
    local skip=0 ex
    for ex in "${EMBEDDED_EXCLUDED_BINS[@]}"; do
      [[ "$base" == "$ex" ]] && skip=1
    done
    [[ "$skip" == "1" ]] && continue
    if [[ -L "$f" ]]; then
      cp -a "$f" "${dst_root}${BIN_DIR}/${base}"
    elif [[ -f "$f" ]]; then
      install -m 0755 "$f" "${dst_root}${BIN_DIR}/${base}"
    fi
  done
  if [[ -x "${dst_root}${BIN_DIR}/aimee-embedded" ]]; then
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee"
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee-server"
  fi
  if [[ -d "${src_prefix}/lib" ]]; then
    cp -a "${src_prefix}/lib/." "${dst_root}${LIB_DIR}/"
  fi
  stage_embedded_modules "${src_prefix}/libexec/aimee-modules" "${dst_root}"
  if [[ -d "${tmp_unpack}/opt/aimee/defaults" ]]; then
    cp -a "${tmp_unpack}/opt/aimee/defaults/." "${dst_root}/opt/aimee/defaults/"
  fi
  stage_embedded_payload_common "${src_prefix}" "${tmp_unpack}" "${dst_root}"
  stage_full_thinclient_extras "${src_prefix}" "${REPO_DIR}" "${dst_root}"
  if [[ ! -x "${dst_root}${BIN_DIR}/aimee-embedded-install" ]]; then
    install -m 0755 "${SCRIPT_PATH}" "${dst_root}${BIN_DIR}/aimee-embedded-install"
  fi

  local grant_dir="${tmp_unpack}/opt/aimee/module-grants/embedded"
  local manifest_file="${tmp_unpack}/opt/aimee/module-grants/embedded.modules"
  [[ -d "${grant_dir}" ]] || grant_dir="${tmp_unpack}/opt/aimee/module-grants/server"
  [[ -f "${manifest_file}" ]] || manifest_file="${tmp_unpack}/opt/aimee/module-grants/server.modules"

  prepare_embedded_module_grants \
    "${grant_dir}" \
    "${manifest_file}" \
    "${dst_root}" \
    "${LIBEXEC_MODULES_DIR}" \
    "${BIN_DIR}"

  _cleanup_temp
}

install_from_source() {
  local src_dir="$1"
  local dst_root="$2"
  if [[ ! -d "${src_dir}" ]]; then
    log_err "source directory not found: ${src_dir}"
    exit 1
  fi

  install_common_support_files "${src_dir}" "${dst_root}"

  # Locate compiled libaimee-client.so (full thin-client C SDK)
  local cli_lib=""
  for cand in \
    "${BUILD_DIR}/libaimee-client.so" \
    "${src_dir}/libaimee-client.so" \
    "${src_dir}/build/libaimee-client.so"; do
    if [[ -n "${cand}" && -f "${cand}" ]]; then
      cli_lib="${cand}"
      break
    fi
  done
  if [[ -n "${cli_lib}" ]]; then
    install -m 0755 "${cli_lib}" "${dst_root}${LIB_DIR}/libaimee-client.so"
  fi

  # Prefer the single combined native Linux `aimee-embedded` binary (which embeds
  # both `aimee-server` and the full `aimee` thin client with direct local UDS
  # transport) and wire `aimee` + `aimee-server` as multicall symlinks to it.
  local emb_bin=""
  for cand in \
    "${src_dir}/aimee-embedded" \
    "${BUILD_DIR}/aimee-embedded" \
    "${src_dir}/src/aimee-embedded"; do
    if [[ -n "${cand}" && -x "${cand}" ]]; then
      emb_bin="${cand}"
      break
    fi
  done

  if [[ -n "${emb_bin}" ]]; then
    install -m 0755 "${emb_bin}" "${dst_root}${BIN_DIR}/aimee-embedded"
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee"
    ln -sfn aimee-embedded "${dst_root}${BIN_DIR}/aimee-server"
  else
    # Fallback for older/custom source layouts that built separate binaries.
    local cli_bin="" srv_bin=""
    for cand in \
      "${BUILD_DIR}/aimee" \
      "${src_dir}/aimee" \
      "${src_dir}/build/aimee" \
      "${src_dir}/src/aimee"; do
      if [[ -n "${cand}" && -x "${cand}" ]]; then
        cli_bin="${cand}"
        break
      fi
    done
    for cand in \
      "${src_dir}/aimee-server" \
      "${src_dir}/src/aimee-server" \
      "${BUILD_DIR}/aimee-server"; do
      if [[ -n "${cand}" && -x "${cand}" ]]; then
        srv_bin="${cand}"
        break
      fi
    done
    if [[ -z "${cli_bin}" || -z "${srv_bin}" ]]; then
      log_err "compiled 'aimee-embedded' binary not found under ${src_dir} (run 'make -C src embedded')"
      exit 1
    fi
    install -m 0755 "${cli_bin}" "${dst_root}${BIN_DIR}/aimee"
    install -m 0755 "${srv_bin}" "${dst_root}${BIN_DIR}/aimee-server"
  fi

  # Locate compiled aimee-runtime-web + SPA
  local web_bin="${RUNTIME_WEB_BIN}"
  if [[ -z "${web_bin}" ]]; then
    for cand in \
      "${src_dir}/aimee-runtime-web" \
      "${src_dir}/runtime-web/aimee-runtime-web" \
      "${BUILD_DIR}/aimee-runtime-web"; do
      if [[ -x "${cand}" ]]; then
        web_bin="${cand}"
        break
      fi
    done
  fi
  if [[ -z "${web_bin}" || ! -x "${web_bin}" ]]; then
    log_err "compiled 'aimee-runtime-web' binary not found (pass --runtime-web-bin or build runtime-web)"
    exit 1
  fi
  install -m 0755 "${web_bin}" "${dst_root}${BIN_DIR}/aimee-runtime-web"

  local spa="${SPA_PATH}"
  if [[ -z "${spa}" ]]; then
    for cand in \
      "${src_dir}/frontend/dist/index.html" \
      "${src_dir}/runtime-web/index.html"; do
      if [[ -f "${cand}" ]]; then
        spa="${cand}"
        break
      fi
    done
  fi
  if [[ -n "${spa}" && -f "${spa}" ]]; then
    install -m 0644 "${spa}" "${dst_root}${SHARE_WEB_DIR}/index.html"
  fi

  # Optional Go module bundle
  local mb="${MODULE_BUNDLE_DIR}"
  if [[ -z "${mb}" && -d "${src_dir}/build/module-runtime" ]]; then
    mb="${src_dir}/build/module-runtime"
  fi
  if [[ -n "${mb}" && -d "${mb}/bin" ]]; then
    stage_embedded_modules "${mb}/bin" "${dst_root}"
    prepare_embedded_module_grants \
      "${mb}/grants/server" \
      "${mb}/server.modules" \
      "${dst_root}" \
      "${LIBEXEC_MODULES_DIR}" \
      "${BIN_DIR}"
  fi

  # Stage aims-db + Aimee native memory runtime bundle (/opt/aimee/memory) so
  # embedded Aimee runs the full aims-db & native memory stack on Linux hosts.
  local mem_src="${MEMORY_BUNDLE_DIR}"
  local mem_tmp=""
  if [[ -z "${mem_src}" && -f "${src_dir}/vendor/aims-memory/bundle.json" && -f "${src_dir}/scripts/check_memory_bundle.py" ]]; then
    local arch_plat=""
    case "$(uname -m)" in
      x86_64) arch_plat="linux-amd64" ;;
    esac
    if [[ -n "${arch_plat}" ]] && command -v python3 >/dev/null 2>&1; then
      mem_tmp="$(mktemp -d)"
      if python3 -I "${src_dir}/scripts/check_memory_bundle.py" --root "${src_dir}" --platform "${arch_plat}" --unpack "${mem_tmp}/bundle" >/dev/null 2>&1; then
        mem_src="${mem_tmp}/bundle"
      else
        log_info "warning: vendor/aims-memory bundle check skipped or failed for ${arch_plat}"
        rm -rf "${mem_tmp}"
        mem_tmp=""
      fi
    fi
  fi
  if [[ -n "${mem_src}" && -d "${mem_src}/bin" && -d "${mem_src}/provision" ]]; then
    install -d \
      "${dst_root}/opt/aimee/memory/source/src/modules" \
      "${dst_root}/opt/aimee/memory/source/tests/baselines/modules"
    cp -a "${mem_src}/bin" "${mem_src}/provision" "${dst_root}/opt/aimee/memory/"
    if [[ -f "${mem_src}/MANIFEST.json" ]]; then
      install -m 0644 "${mem_src}/MANIFEST.json" "${dst_root}/opt/aimee/memory/MANIFEST.json"
    fi
    if [[ -f "${src_dir}/src/modules/process-contracts.json" ]]; then
      install -m 0644 "${src_dir}/src/modules/process-contracts.json" \
        "${dst_root}/opt/aimee/memory/source/src/modules/process-contracts.json"
    elif [[ -f "${mem_src}/source/src/modules/process-contracts.json" ]]; then
      install -m 0644 "${mem_src}/source/src/modules/process-contracts.json" \
        "${dst_root}/opt/aimee/memory/source/src/modules/process-contracts.json"
    fi
    if [[ -f "${src_dir}/tests/baselines/modules/canonical-inventory.yaml" ]]; then
      install -m 0644 "${src_dir}/tests/baselines/modules/canonical-inventory.yaml" \
        "${dst_root}/opt/aimee/memory/source/tests/baselines/modules/canonical-inventory.yaml"
    elif [[ -f "${mem_src}/source/tests/baselines/modules/canonical-inventory.yaml" ]]; then
      install -m 0644 "${mem_src}/source/tests/baselines/modules/canonical-inventory.yaml" \
        "${dst_root}/opt/aimee/memory/source/tests/baselines/modules/canonical-inventory.yaml"
    fi
  fi
  if [[ -n "${mem_tmp}" ]]; then
    rm -rf "${mem_tmp}"
  fi
  stage_full_thinclient_extras "${src_dir}" "${src_dir}" "${dst_root}"
}

render_systemd_unit() {
  local unit_path="$1"
  mkdir -p "$(dirname "${unit_path}")"
  cat > "${unit_path}" <<EOF
[Unit]
Description=Aimee Embedded Server (${SERVICE_NAME} — mTLS :${API_PORT} & Embedded Dashboard ${WEB_BASE_PATH})
Documentation=https://github.com/RakuenSoftware/aimee
After=network-online.target postgresql.service
Wants=network-online.target postgresql.service

[Service]
Type=simple
Environment=AIMEE_DEPLOYMENT_PROFILE=embedded
Environment=AIMEE_WFE_ENGINE=off
Environment=AIMEE_MODULE_ROUNDTABLE=off
Environment=AIMEE_NO_TINI=1
Environment=AIMEE_HOME=${AIMEE_HOME_DIR}
Environment=AIMEE_MODULES_DIR=${LIBEXEC_MODULES_DIR}
Environment=AIMEE_WEB_BIND=${WEB_BIND}
Environment=AIMEE_WEB_NO_TLS=${WEB_NO_TLS}
Environment=AIMEE_WEB_BASE_PATH=${WEB_BASE_PATH}
Environment=AIMEE_MEMORY_PROVISION=${MEMORY_PROVISION}
Environment=MALLOC_ARENA_MAX=2
EnvironmentFile=-${ENV_FILE}
ExecStart=${BIN_DIR}/aimee-embedded-entrypoint
Restart=on-failure
RestartSec=5
TimeoutStopSec=30
LimitSTACK=67108864
LimitCORE=0
PrivateTmp=yes
RuntimeDirectory=aimee
RuntimeDirectoryMode=0750

[Install]
WantedBy=multi-user.target
EOF
  chmod 0644 "${unit_path}"
}

# Write/update ONLY non-secret embedded configuration keys in ENV_FILE.
# Preserves pre-existing host/hookup keys (AIMEE_UPSTREAM_URL, AIMEE_KB_API_URL,
# AIMEE_STORE_URL, trusted-proxy settings, memory accounts, synthesis/qdrant/embedder)
# across in-place upgrades unless explicitly overridden on the command line.
write_embedded_env_file() {
  local target_file="$1"
  mkdir -p "$(dirname "${target_file}")"
  local tmp_file
  tmp_file="$(mktemp "$(dirname "${target_file}")/.aimee-env.XXXXXX")"

  local existing_upstream="" existing_upstream_prof="" existing_kb="" existing_store="" existing_tp_secret=""
  local existing_tp_hdr="" existing_tp_admin="" existing_mem_accts=""
  local existing_qdrant="" existing_embedder="" existing_synth_ep=""
  local existing_synth_model="" existing_typed_facts=""
  if [[ -f "${target_file}" ]]; then
    _read_env_val() {
      sed -n "s/^${1}=//p" "${target_file}" | tail -n 1
    }
    local existing_web_bind existing_web_no_tls existing_web_base_path existing_mem_prov
    existing_web_bind="$(_read_env_val AIMEE_WEB_BIND)"
    existing_web_no_tls="$(_read_env_val AIMEE_WEB_NO_TLS)"
    existing_web_base_path="$(_read_env_val AIMEE_WEB_BASE_PATH)"
    existing_mem_prov="$(_read_env_val AIMEE_MEMORY_PROVISION)"
    existing_upstream="$(_read_env_val AIMEE_UPSTREAM_URL)"
    existing_upstream_prof="$(_read_env_val AIMEE_UPSTREAM_PROFILE_DIR)"
    existing_kb="$(_read_env_val AIMEE_KB_API_URL)"
    existing_store="$(_read_env_val AIMEE_STORE_URL)"
    existing_tp_secret="$(_read_env_val AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE)"
    existing_tp_hdr="$(_read_env_val AIMEE_WEB_TRUSTED_PROXY_USER_HEADER)"
    existing_tp_admin="$(_read_env_val AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER)"
    existing_mem_accts="$(_read_env_val AIMEE_MEMORY_ACCOUNTS)"
    existing_qdrant="$(_read_env_val AIMEE_QDRANT_URL)"
    existing_embedder="$(_read_env_val EMBEDDER_URL)"
    existing_synth_ep="$(_read_env_val SYNTHESIS_ENDPOINT)"
    existing_synth_model="$(_read_env_val SYNTHESIS_MODEL)"
    existing_typed_facts="$(_read_env_val AIMEE_MEMORY_TYPED_FACTS)"

    # Preserve unrelated non-secret lines if file already exists, replacing managed keys
    grep -vE '^(AIMEE_DEPLOYMENT_PROFILE|AIMEE_WFE_ENGINE|AIMEE_MODULE_ROUNDTABLE|AIMEE_NO_TINI|AIMEE_HOME|AIMEE_MODULES_DIR|AIMEE_WEB_BIND|AIMEE_WEB_NO_TLS|AIMEE_WEB_BASE_PATH|AIMEE_UPSTREAM_URL|AIMEE_UPSTREAM_PROFILE_DIR|AIMEE_KB_API_URL|AIMEE_STORE_URL|AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE|AIMEE_WEB_TRUSTED_PROXY_USER_HEADER|AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER|AIMEE_MEMORY_PROVISION|AIMEE_MEMORY_ACCOUNTS|AIMEE_QDRANT_URL|EMBEDDER_URL|SYNTHESIS_ENDPOINT|SYNTHESIS_MODEL|AIMEE_MEMORY_TYPED_FACTS)=' \
      "${target_file}" > "${tmp_file}" 2>/dev/null || true
  fi

  local eff_web_bind="${WEB_BIND}"
  [[ "${SET_WEB_BIND}" == "0" && -n "${existing_web_bind:-}" ]] && eff_web_bind="${existing_web_bind}"
  local eff_web_no_tls="${WEB_NO_TLS}"
  [[ "${SET_WEB_NO_TLS}" == "0" && -n "${existing_web_no_tls:-}" ]] && eff_web_no_tls="${existing_web_no_tls}"
  local eff_web_base_path="${WEB_BASE_PATH}"
  [[ "${SET_WEB_BASE_PATH}" == "0" && -n "${existing_web_base_path:-}" ]] && eff_web_base_path="${existing_web_base_path}"
  local eff_mem_prov="${MEMORY_PROVISION}"
  [[ "${SET_MEMORY_PROVISION}" == "0" && -n "${existing_mem_prov:-}" ]] && eff_mem_prov="${existing_mem_prov}"

  local eff_upstream="${UPSTREAM_URL:-${existing_upstream}}"
  local eff_upstream_prof="${existing_upstream_prof}"
  if [[ -n "${eff_upstream}" && -z "${eff_upstream_prof}" && -n "${PROFILE_DIR}" ]]; then
    eff_upstream_prof="${PROFILE_DIR}"
  fi
  local eff_kb="${KB_URL:-${existing_kb}}"
  local eff_store="${STORE_URL:-${existing_store}}"
  local eff_tp_secret="${TRUSTED_PROXY_SECRET_FILE:-${existing_tp_secret}}"
  local eff_tp_hdr="${TRUSTED_PROXY_USER_HEADER:-${existing_tp_hdr}}"
  local eff_tp_admin="${TRUSTED_PROXY_ADMIN_USER:-${existing_tp_admin}}"
  local eff_mem_accts="${MEMORY_ACCOUNTS:-${existing_mem_accts}}"
  local eff_qdrant="${QDRANT_URL:-${existing_qdrant}}"
  local eff_embedder="${EMBEDDER_URL:-${existing_embedder}}"
  local eff_synth_ep="${SYNTHESIS_ENDPOINT:-${existing_synth_ep}}"
  local eff_synth_model="${SYNTHESIS_MODEL:-${existing_synth_model}}"

  {
    printf 'AIMEE_DEPLOYMENT_PROFILE=embedded\n'
    printf 'AIMEE_WFE_ENGINE=off\n'
    printf 'AIMEE_MODULE_ROUNDTABLE=off\n'
    printf 'AIMEE_NO_TINI=1\n'
    printf 'AIMEE_HOME=%s\n' "${AIMEE_HOME_DIR}"
    printf 'AIMEE_MODULES_DIR=%s\n' "${LIBEXEC_MODULES_DIR}"
    printf 'AIMEE_WEB_BIND=%s\n' "${eff_web_bind}"
    printf 'AIMEE_WEB_NO_TLS=%s\n' "${eff_web_no_tls}"
    printf 'AIMEE_WEB_BASE_PATH=%s\n' "${eff_web_base_path}"
    printf 'AIMEE_MEMORY_PROVISION=%s\n' "${eff_mem_prov}"
    if [[ -n "${eff_upstream}" ]]; then
      printf 'AIMEE_UPSTREAM_URL=%s\n' "${eff_upstream}"
      if [[ -n "${eff_upstream_prof}" ]]; then
        printf 'AIMEE_UPSTREAM_PROFILE_DIR=%s\n' "${eff_upstream_prof}"
      fi
    fi
    if [[ -n "${eff_kb}" ]]; then
      printf 'AIMEE_KB_API_URL=%s\n' "${eff_kb}"
    fi
    if [[ -n "${eff_store}" ]]; then
      printf 'AIMEE_STORE_URL=%s\n' "${eff_store}"
    fi
    if [[ -n "${eff_tp_secret}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=%s\n' "${eff_tp_secret}"
    fi
    if [[ -n "${eff_tp_hdr}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_USER_HEADER=%s\n' "${eff_tp_hdr}"
    fi
    if [[ -n "${eff_tp_admin}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER=%s\n' "${eff_tp_admin}"
    fi
    if [[ -n "${eff_mem_accts}" ]]; then
      printf 'AIMEE_MEMORY_ACCOUNTS=%s\n' "${eff_mem_accts}"
    fi
    if [[ -n "${eff_qdrant}" ]]; then
      printf 'AIMEE_QDRANT_URL=%s\n' "${eff_qdrant}"
    fi
    if [[ -n "${eff_embedder}" ]]; then
      printf 'EMBEDDER_URL=%s\n' "${eff_embedder}"
    fi
    if [[ -n "${eff_synth_ep}" ]]; then
      printf 'SYNTHESIS_ENDPOINT=%s\n' "${eff_synth_ep}"
    fi
    if [[ -n "${eff_synth_model}" ]]; then
      printf 'SYNTHESIS_MODEL=%s\n' "${eff_synth_model}"
      if [[ -n "${SYNTHESIS_MODEL}" ]]; then
        printf 'AIMEE_MEMORY_TYPED_FACTS=on\n'
      elif [[ -n "${existing_typed_facts}" ]]; then
        printf 'AIMEE_MEMORY_TYPED_FACTS=%s\n' "${existing_typed_facts}"
      fi
    elif [[ -n "${existing_typed_facts}" ]]; then
      printf 'AIMEE_MEMORY_TYPED_FACTS=%s\n' "${existing_typed_facts}"
    fi
  } >> "${tmp_file}"

  if [[ -f "${target_file}" ]]; then
    chmod --reference="${target_file}" "${tmp_file}" 2>/dev/null || chmod 0640 "${tmp_file}"
    if [[ "$(id -u)" -eq 0 ]]; then
      chown --reference="${target_file}" "${tmp_file}" 2>/dev/null || true
    fi
  else
    chmod 0640 "${tmp_file}"
  fi
  mv -f "${tmp_file}" "${target_file}"
}

# Update ONLY upstream metadata keys (AIMEE_UPSTREAM_URL and optional AIMEE_KB_API_URL)
# in an existing ENV_FILE during `hookup`, preserving all host-managed settings
# (AIMEE_MEMORY_ACCOUNTS, SYNTHESIS_*, AIMEE_MEMORY_TYPED_FACTS, trusted-proxy keys, etc.).
update_embedded_env_upstream() {
  local target_file="$1"
  local mode="$2"
  if [[ ! -f "${target_file}" ]]; then
    write_embedded_env_file "${target_file}"
    return 0
  fi

  mkdir -p "$(dirname "${target_file}")"
  local tmp_file
  tmp_file="$(mktemp "$(dirname "${target_file}")/.aimee-env.XXXXXX")"

  local strip_re='^(AIMEE_UPSTREAM_URL|AIMEE_UPSTREAM_PROFILE_DIR)='
  if [[ -n "${KB_URL}" || "${mode}" == "local" ]]; then
    strip_re='^(AIMEE_UPSTREAM_URL|AIMEE_UPSTREAM_PROFILE_DIR|AIMEE_KB_API_URL)='
  fi
  grep -vE "${strip_re}" "${target_file}" > "${tmp_file}" 2>/dev/null || true

  if [[ "${mode}" == "remote" && -n "${UPSTREAM_URL}" ]]; then
    printf 'AIMEE_UPSTREAM_URL=%s\n' "${UPSTREAM_URL}" >> "${tmp_file}"
    if [[ -n "${PROFILE_DIR}" ]]; then
      printf 'AIMEE_UPSTREAM_PROFILE_DIR=%s\n' "${PROFILE_DIR}" >> "${tmp_file}"
    fi
  fi
  if [[ -n "${KB_URL}" ]]; then
    printf 'AIMEE_KB_API_URL=%s\n' "${KB_URL}" >> "${tmp_file}"
  fi

  if ! chmod --reference="${target_file}" "${tmp_file}" 2>/dev/null; then
    chmod 0640 "${tmp_file}"
  fi
  if [[ "$(id -u)" -eq 0 ]]; then
    chown --reference="${target_file}" "${tmp_file}" 2>/dev/null || true
  fi
  mv -f "${tmp_file}" "${target_file}"
}

ensure_system_user_and_dirs() {
  if ! id -u "${AIMEE_USER}" >/dev/null 2>&1; then
    useradd --system --user-group --home-dir "${AIMEE_HOME_DIR}" --create-home \
      --shell /usr/sbin/nologin "${AIMEE_USER}"
  fi
  # Traverse-only for group aimee (0710) so group-authorized local callers
  # (embedded thin client / aimee-native) can connect directly to
  # aimee-http.sock (0660) over UDS without reading private 0600/0700 files.
  install -d -m 0710 -o "${AIMEE_USER}" -g "${AIMEE_USER}" "${AIMEE_HOME_DIR}"
  install -d -m 0755 -o "${AIMEE_USER}" -g "${AIMEE_USER}" /opt/aims-memory
  install -d -m 0750 -o "${AIMEE_USER}" -g "${AIMEE_USER}" /run/aimee
  local local_u
  for local_u in "${OPERATOR_USER}" "${PROFILE_OWNER%%:*}"; do
    if [[ -n "${local_u}" && "${local_u}" != "root" && "${local_u}" != "${AIMEE_USER}" ]] && id -u "${local_u}" >/dev/null 2>&1; then
      usermod -aG "${AIMEE_USER}" "${local_u}" 2>/dev/null || true
    fi
  done
}

setup_local_postgres_if_requested() {
  [[ "${SETUP_LOCAL_POSTGRES}" == "1" ]] || return 0
  [[ "${SKIP_POSTGRES}" == "1" ]] && return 0
  [[ -n "${STORE_URL}" ]] && return 0
  if ! command -v psql >/dev/null 2>&1 || ! id -u postgres >/dev/null 2>&1; then
    log_info "local PostgreSQL not installed; skipping automatic DB provisioning (set AIMEE_STORE_URL manually)"
    return 0
  fi
  runuser -u postgres -- psql -tAc "SELECT 1 FROM pg_roles WHERE rolname='aimee'" | grep -q 1 || \
    runuser -u postgres -- createuser --no-superuser --no-createdb --no-createrole aimee
  runuser -u postgres -- psql -tAc "SELECT 1 FROM pg_database WHERE datname='aimee'" | grep -q 1 || \
    runuser -u postgres -- createdb -O aimee aimee
  if [[ -z "${STORE_URL}" ]]; then
    STORE_URL="postgresql:///aimee?host=/var/run/postgresql&user=aimee"
  fi
}

verify_mtls_profile_json() {
  local dir="$1"
  local enrolled="true"
  local secure="true"
  local issues=()

  if [[ ! -d "${dir}" ]] || [[ -L "${dir}" ]]; then
    enrolled="false"
    secure="false"
    issues+=("profile directory missing or symlink: ${dir}")
  else
    local dmode
    dmode="$(stat -c '%a' "${dir}" 2>/dev/null || echo '')"
    if [[ "${dmode}" != "700" ]]; then
      secure="false"
      issues+=("profile directory mode is ${dmode}, expected 700")
    fi
    local rel fpath fmode
    for rel in remote.conf tls/client.crt tls/client.key remote-ca.pem; do
      fpath="${dir}/${rel}"
      if [[ -L "${fpath}" ]]; then
        enrolled="false"
        secure="false"
        issues+=("${rel} must not be a symlink")
      elif [[ ! -f "${fpath}" ]]; then
        enrolled="false"
        issues+=("missing ${rel}")
      else
        fmode="$(stat -c '%a' "${fpath}" 2>/dev/null || echo '')"
        if [[ "${fmode}" != "600" ]]; then
          secure="false"
          issues+=("${rel} mode is ${fmode}, expected 600")
        fi
      fi
    done
  fi

  local issues_json="["
  local i
  for (( i = 0; i < ${#issues[@]}; i++ )); do
    [[ $i -gt 0 ]] && issues_json+=","
    issues_json+="\"$(json_escape "${issues[$i]}")\""
  done
  issues_json+="]"
  printf '{"profile_dir":"%s","enrolled":%s,"secure":%s,"issues":%s}' \
    "$(json_escape "${dir}")" "${enrolled}" "${secure}" "${issues_json}"
}

fix_profile_permissions() {
  local dir="$1"
  mkdir -p "${dir}/tls"
  chmod 0700 "${dir}" "${dir}/tls"
  local rel fpath
  for rel in remote.conf tls/client.crt tls/client.key remote-ca.pem; do
    fpath="${dir}/${rel}"
    if [[ -f "${fpath}" && ! -L "${fpath}" ]]; then
      chmod 0600 "${fpath}"
    fi
  done
  if [[ -n "${PROFILE_OWNER}" && "$(id -u)" -eq 0 ]]; then
    chown -R "${PROFILE_OWNER}" "${dir}" 2>/dev/null || true
  fi
}

resolve_aimee_cli() {
  if [[ -x "${BIN_DIR}/aimee" ]]; then
    printf '%s' "${BIN_DIR}/aimee"
  elif command -v aimee >/dev/null 2>&1; then
    command -v aimee
  else
    printf '%s' "${BIN_DIR}/aimee"
  fi
}

resolve_native_service_unit() {
  if [[ "${SMOOTHLLM_MODE}" == "1" ]] && command -v systemctl >/dev/null 2>&1; then
    if systemctl list-unit-files aimee-native-smoothinfer.service >/dev/null 2>&1 && \
       systemctl list-unit-files aimee-native-smoothinfer.service 2>/dev/null | grep -q 'aimee-native-smoothinfer\.service'; then
      printf '%s' "aimee-native-smoothinfer.service"
      return 0
    fi
  fi
  printf '%s' "${NATIVE_UNIT_NAME}"
}

resolve_embedded_configure_bin() {
  if [[ -x "${BIN_DIR}/aimee-embedded-configure" ]]; then
    printf '%s' "${BIN_DIR}/aimee-embedded-configure"
  elif [[ -f "${REPO_DIR}/deploy/embedded/aimee-embedded-configure.py" ]]; then
    printf '%s' "${REPO_DIR}/deploy/embedded/aimee-embedded-configure.py"
  elif command -v aimee-embedded-configure >/dev/null 2>&1; then
    command -v aimee-embedded-configure
  else
    printf ''
  fi
}

run_embedded_configure_helper() {
  local helper
  helper="$(resolve_embedded_configure_bin)"
  if [[ -z "${helper}" ]] || ! command -v python3 >/dev/null 2>&1; then
    return 127
  fi
  python3 "${helper}" "$@"
}

sync_aimee_native_after_profile_change() {
  local prefer_mtls="${1:-0}"
  if [[ "${CONFIGURE_NATIVE}" != "1" ]]; then
    printf '{"skipped":true,"reason":"disabled"}'
    return 0
  fi
  local helper
  helper="$(resolve_embedded_configure_bin)"
  if [[ -z "${helper}" ]] || ! command -v python3 >/dev/null 2>&1; then
    printf '{"skipped":true,"reason":"configure_helper_unavailable"}'
    return 0
  fi

  local cmd=(
    configure-native
    --prefix "${PREFIX}"
    --home "${AIMEE_HOME_DIR}"
    --server-user "${AIMEE_USER}"
    --profile-dir "${PROFILE_DIR}"
    --aimee-native-root "${AIMEE_NATIVE_ROOT}"
    --native-env-file "${NATIVE_ENV_FILE}"
    --native-listen "${NATIVE_LISTEN}"
    --native-store "${NATIVE_STORE}"
    --native-limit-tokens "${NATIVE_LIMIT_TOKENS}"
    --native-budget-tokens "${NATIVE_BUDGET_TOKENS}"
    --json
  )
  [[ "${prefer_mtls}" == "1" ]] && cmd+=(--prefer-mtls)
  [[ -n "${PROFILE_OWNER}" ]] && cmd+=(--profile-owner "${PROFILE_OWNER}")
  [[ -n "${AIMEE_NATIVE_BIN}" ]] && cmd+=(--aimee-native-bin "${AIMEE_NATIVE_BIN}")
  [[ -n "${NATIVE_ENGINE}" ]] && cmd+=(--native-engine "${NATIVE_ENGINE}")
  [[ -n "${NATIVE_MODEL}" ]] && cmd+=(--native-model "${NATIVE_MODEL}")
  [[ -n "${LLM_URL}" ]] && cmd+=(--llm-url "${LLM_URL}")
  [[ -n "${LLM_MODEL}" ]] && cmd+=(--llm-model "${LLM_MODEL}")
  [[ "${NATIVE_TOOLS}" == "0" ]] && cmd+=(--no-native-tools)
  [[ "${SMOOTHLLM_MODE}" == "1" ]] && cmd+=(--smoothllm)
  [[ "${AUTO_PROBE}" == "0" ]] && cmd+=(--no-probe)

  local out=""
  local nrc=0
  out="$(run_embedded_configure_helper "${cmd[@]}" 2>/dev/null)" || nrc=$?
  if [[ -n "${out}" && "${out}" == \{*\} ]]; then
    printf '%s' "${out}"
  else
    printf '{"ok":false,"connected":false,"returncode":%d}' "${nrc}"
  fi
  if [[ "${nrc}" -ne 0 ]]; then
    log_err "warning: aimee-native sync returned rc=${nrc} during hookup"
  fi
  return 0
}

do_configure() {
  if [[ "${DRY_RUN}" == "1" ]]; then
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"configure","dry_run":true,"prefix":"%s","home":"%s","env_file":"%s","profile_dir":"%s","profile_owner":"%s","auto_enroll":%s,"configure_native":%s,"aimee_native_root":"%s","llm_url":"%s","smoothllm":%s}\n' \
        "$(json_escape "${PREFIX}")" \
        "$(json_escape "${AIMEE_HOME_DIR}")" \
        "$(json_escape "${ENV_FILE}")" \
        "$(json_escape "${PROFILE_DIR}")" \
        "$(json_escape "${PROFILE_OWNER}")" \
        "$([[ "${AUTO_ENROLL}" == "1" ]] && echo true || echo false)" \
        "$([[ "${CONFIGURE_NATIVE}" == "1" ]] && echo true || echo false)" \
        "$(json_escape "${AIMEE_NATIVE_ROOT}")" \
        "$(json_escape "${LLM_URL}")" \
        "$([[ "${SMOOTHLLM_MODE}" == "1" ]] && echo true || echo false)"
    else
      log_info "[dry-run] configure embedded host (home=${AIMEE_HOME_DIR}, profile=${PROFILE_DIR}, aimee_native_root=${AIMEE_NATIVE_ROOT})"
    fi
    return 0
  fi

  local cli_bin
  cli_bin="$(resolve_aimee_cli)"
  local cmd=(
    configure
    --prefix "${PREFIX}"
    --home "${AIMEE_HOME_DIR}"
    --server-user "${AIMEE_USER}"
    --api-port "${API_PORT}"
    --env-file "${ENV_FILE}"
    --profile-dir "${PROFILE_DIR}"
    --cli-bin "${cli_bin}"
    --aimee-native-root "${AIMEE_NATIVE_ROOT}"
    --native-env-file "${NATIVE_ENV_FILE}"
    --native-listen "${NATIVE_LISTEN}"
    --native-store "${NATIVE_STORE}"
    --native-limit-tokens "${NATIVE_LIMIT_TOKENS}"
    --native-budget-tokens "${NATIVE_BUDGET_TOKENS}"
  )
  [[ -n "${PROFILE_OWNER}" ]] && cmd+=(--profile-owner "${PROFILE_OWNER}")
  [[ -n "${OPERATOR_USER}" ]] && cmd+=(--operator-user "${OPERATOR_USER}")
  [[ -n "${AIMEE_NATIVE_BIN}" ]] && cmd+=(--aimee-native-bin "${AIMEE_NATIVE_BIN}")
  [[ -n "${NATIVE_ENGINE}" ]] && cmd+=(--native-engine "${NATIVE_ENGINE}")
  [[ -n "${NATIVE_MODEL}" ]] && cmd+=(--native-model "${NATIVE_MODEL}")
  [[ -n "${LLM_URL}" ]] && cmd+=(--llm-url "${LLM_URL}")
  [[ -n "${LLM_MODEL}" ]] && cmd+=(--llm-model "${LLM_MODEL}")
  [[ -n "${QDRANT_URL}" ]] && cmd+=(--qdrant-url "${QDRANT_URL}")
  [[ -n "${EMBEDDER_URL}" ]] && cmd+=(--embedder-url "${EMBEDDER_URL}")
  [[ -n "${SYNTHESIS_ENDPOINT}" ]] && cmd+=(--synthesis-endpoint "${SYNTHESIS_ENDPOINT}")
  [[ -n "${SYNTHESIS_MODEL}" ]] && cmd+=(--synthesis-model "${SYNTHESIS_MODEL}")
  [[ "${AUTO_ENROLL}" == "1" ]] && cmd+=(--enroll-local)
  [[ "${CONFIGURE_NATIVE}" == "0" ]] && cmd+=(--no-aimee-native)
  [[ "${NATIVE_TOOLS}" == "0" ]] && cmd+=(--no-native-tools)
  [[ "${SMOOTHLLM_MODE}" == "1" ]] && cmd+=(--smoothllm)
  [[ "${AUTO_PROBE}" == "0" ]] && cmd+=(--no-probe)
  [[ "${JSON_OUT}" == "1" ]] && cmd+=(--json)

  run_embedded_configure_helper "${cmd[@]}"
}

do_hookup() {
  local mode="${HOOKUP_MODE}"
  local endpoint="${UPSTREAM_URL}"
  if [[ -z "${mode}" ]]; then
    if [[ -n "${endpoint}" && ! "${endpoint}" =~ ^https://(127\.0\.0\.1|localhost|\[::1\])(:[0-9]+)?(/.*)?$ ]]; then
      mode="remote"
    else
      mode="local"
    fi
  fi
  if [[ -z "${endpoint}" ]]; then
    endpoint="https://127.0.0.1:${API_PORT}"
  fi
  validate_https_url "${endpoint}" "endpoint"

  # Read single-use invitation/bearer from stdin (never argv, never logged, never persisted in env)
  local token=""
  if [[ "${INVITATION_STDIN}" == "1" ]]; then
    if ! IFS= read -r token; then
      token=""
    fi
    token="${token%$'\r'}"
    if [[ -z "${token}" ]]; then
      log_err "--invitation-stdin provided but stdin was empty"
      exit 2
    fi
  elif [[ "${mode}" == "remote" && "${DRY_RUN}" == "0" ]]; then
    if [[ "${NON_INTERACTIVE}" == "1" ]]; then
      log_err "remote hookup in --non-interactive mode requires --invitation-stdin"
      exit 2
    fi
    printf 'Paste single-use Aimee enrollment token/bearer for %s: ' "${endpoint}" >&2
    IFS= read -rs token
    printf '\n' >&2
    if [[ -z "${token}" ]]; then
      log_err "empty enrollment token"
      exit 2
    fi
  fi

  local cli_bin
  cli_bin="$(resolve_aimee_cli)"

  if [[ "${DRY_RUN}" == "1" ]]; then
    token=""
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"hookup","dry_run":true,"mode":"%s","endpoint":"%s","kb_url":"%s","profile_dir":"%s","profile_owner":"%s","cli_bin":"%s","env_file":"%s","invitation_stdin":%s}\n' \
        "$(json_escape "${mode}")" \
        "$(json_escape "${endpoint}")" \
        "$(json_escape "${KB_URL}")" \
        "$(json_escape "${PROFILE_DIR}")" \
        "$(json_escape "${PROFILE_OWNER}")" \
        "$(json_escape "${cli_bin}")" \
        "$(json_escape "${ENV_FILE}")" \
        "$([[ "${INVITATION_STDIN}" == "1" ]] && echo true || echo false)"
    else
      log_info "[dry-run] hookup mode=${mode} endpoint=${endpoint} profile_dir=${PROFILE_DIR} cli=${cli_bin}"
    fi
    return 0
  fi

  if [[ ! -x "${cli_bin}" ]]; then
    token=""
    log_err "aimee thin CLI not found at ${cli_bin}; run install first"
    exit 1
  fi

  mkdir -p "${PROFILE_DIR}/tls"
  chmod 0700 "${PROFILE_DIR}" "${PROFILE_DIR}/tls"

  # Perform trust pinning + mTLS client cert enrollment without ever putting token in argv.
  # Disable client keepalive during `remote set` so even pre-fix CLI binaries re-handshake
  # with the newly enrolled mTLS client cert during the post-enrollment auth probe.
  local rc=0
  if [[ -n "${token}" ]]; then
    # When pairing with a fresh invitation/bearer token, stash any prior client
    # cert/key so `aimee remote set` actually signs and binds a new certificate
    # against this invitation instead of reusing an old/unbound cert (restoring
    # the backup if pairing fails).
    local stash_dir=""
    if [[ -f "${PROFILE_DIR}/tls/client.crt" || -f "${PROFILE_DIR}/tls/client.key" || -f "${PROFILE_DIR}/remote.conf" || -f "${PROFILE_DIR}/remote-ca.pem" ]]; then
      stash_dir="$(mktemp -d "${PROFILE_DIR}/.hookup-stash.XXXXXX")"
      chmod 0700 "${stash_dir}"
      [[ -f "${PROFILE_DIR}/remote.conf" ]] && mv -f "${PROFILE_DIR}/remote.conf" "${stash_dir}/remote.conf"
      [[ -f "${PROFILE_DIR}/remote-ca.pem" ]] && mv -f "${PROFILE_DIR}/remote-ca.pem" "${stash_dir}/remote-ca.pem"
      [[ -f "${PROFILE_DIR}/tls/client.crt" ]] && mv -f "${PROFILE_DIR}/tls/client.crt" "${stash_dir}/client.crt"
      [[ -f "${PROFILE_DIR}/tls/client.key" ]] && mv -f "${PROFILE_DIR}/tls/client.key" "${stash_dir}/client.key"
    fi

    printf '%s\n' "${token}" | AIMEE_HOME="${PROFILE_DIR}" AIMEE_TRANSPORT_SERVER_KEEPALIVE_ENABLED=0 "${cli_bin}" remote set "${endpoint}" --token-stdin >/dev/null || rc=$?
    token=""
    # IMPORTANT: `aimee remote set` already signs and binds an mTLS client certificate
    # against the supplied user/device invitation (`remote_client_grants`). Do NOT run
    # `aimee remote enroll` when `tls/client.crt` and `tls/client.key` are already
    # present — calling `/v1/api/enroll_bearer` would replace the account-bound cert
    # with an unbound Vault bearer cert that `aims-db` rejects on personal memory calls.
    if [[ "${rc}" -eq 0 ]] && { [[ ! -f "${PROFILE_DIR}/tls/client.crt" ]] || [[ ! -f "${PROFILE_DIR}/tls/client.key" ]]; }; then
      AIMEE_HOME="${PROFILE_DIR}" AIMEE_TRANSPORT_SERVER_KEEPALIVE_ENABLED=0 "${cli_bin}" remote enroll >/dev/null || rc=$?
    fi

    if [[ -n "${stash_dir}" ]]; then
      if [[ "${rc}" -ne 0 ]]; then
        rm -f "${PROFILE_DIR}/remote.conf" "${PROFILE_DIR}/remote-ca.pem" \
              "${PROFILE_DIR}/tls/client.crt" "${PROFILE_DIR}/tls/client.key" 2>/dev/null || true
        [[ -f "${stash_dir}/remote.conf" ]] && mv -f "${stash_dir}/remote.conf" "${PROFILE_DIR}/remote.conf"
        [[ -f "${stash_dir}/remote-ca.pem" ]] && mv -f "${stash_dir}/remote-ca.pem" "${PROFILE_DIR}/remote-ca.pem"
        [[ -f "${stash_dir}/client.crt" ]] && mv -f "${stash_dir}/client.crt" "${PROFILE_DIR}/tls/client.crt"
        [[ -f "${stash_dir}/client.key" ]] && mv -f "${stash_dir}/client.key" "${PROFILE_DIR}/tls/client.key"
      fi
      rm -rf "${stash_dir}"
    fi
  elif [[ "${mode}" == "local" ]]; then
    # Switching back to local embedded authority: clear stale remote credentials so
    # `aimee-native` cleanly returns to same-host UDS without leaking Vault bearer slots
    # or blocking on :8743. Only enroll local mTLS if an older pre-UDS aimee-native
    # requires it (or local socket is unavailable and --auto-enroll is requested).
    rm -f "${PROFILE_DIR}/remote.conf" "${PROFILE_DIR}/remote-ca.pem" \
          "${PROFILE_DIR}/tls/client.crt" "${PROFILE_DIR}/tls/client.key" 2>/dev/null || true
    local need_local_mtls=0
    local native_bin_chk="${AIMEE_NATIVE_BIN}"
    if [[ -z "${native_bin_chk}" ]]; then
      for cand in "${BIN_DIR}/aimee-native" /usr/bin/aimee-native /usr/local/bin/aimee-native; do
        if [[ -x "${cand}" ]]; then
          native_bin_chk="${cand}"
          break
        fi
      done
    fi
    if [[ "${AUTO_ENROLL}" == "1" ]] && [[ -n "${native_bin_chk}" ]] && \
       ! "${native_bin_chk}" connect-embedded --help >/dev/null 2>&1; then
      need_local_mtls=1
    fi
    if [[ "${need_local_mtls}" == "1" ]]; then
      local enroll_cmd=(
        enroll-local
        --prefix "${PREFIX}"
        --home "${AIMEE_HOME_DIR}"
        --server-user "${AIMEE_USER}"
        --api-port "${API_PORT}"
        --profile-dir "${PROFILE_DIR}"
        --cli-bin "${cli_bin}"
      )
      [[ -n "${PROFILE_OWNER}" ]] && enroll_cmd+=(--profile-owner "${PROFILE_OWNER}")
      if ! run_embedded_configure_helper "${enroll_cmd[@]}" >/dev/null 2>&1; then
        AIMEE_HOME="${PROFILE_DIR}" AIMEE_TRANSPORT_SERVER_KEEPALIVE_ENABLED=0 "${cli_bin}" remote set "${endpoint}" >/dev/null || rc=$?
      fi
    fi
  fi

  fix_profile_permissions "${PROFILE_DIR}"
  local native_json='{"skipped":true}'
  if [[ "${rc}" -eq 0 ]]; then
    if [[ "${mode}" == "remote" ]]; then
      native_json="$(sync_aimee_native_after_profile_change 1)"
    else
      native_json="$(sync_aimee_native_after_profile_change 0)"
    fi
  fi

  # Update ONLY non-secret upstream metadata in ENV_FILE when writable or root,
  # preserving all existing host/SmoothLLM configuration keys.
  if [[ "${rc}" -eq 0 ]] && [[ -w "$(dirname "${ENV_FILE}")" || "$(id -u)" -eq 0 ]]; then
    if [[ "${mode}" == "remote" ]]; then
      UPSTREAM_URL="${endpoint}"
    else
      UPSTREAM_URL=""
    fi
    update_embedded_env_upstream "${ENV_FILE}" "${mode}"
    if [[ "${RELOAD_SERVICE}" == "1" && "${NO_SYSTEMD}" == "0" ]] && command -v systemctl >/dev/null 2>&1; then
      if systemctl is-active --quiet "${UNIT_NAME}" 2>/dev/null; then
        systemctl restart "${UNIT_NAME}" >/dev/null 2>&1 || true
      fi
      local active_native_unit
      active_native_unit="$(resolve_native_service_unit)"
      if systemctl is-active --quiet "${active_native_unit}" 2>/dev/null; then
        systemctl restart "${active_native_unit}" >/dev/null 2>&1 || true
      fi
    fi
  fi

  local mtls_json
  mtls_json="$(verify_mtls_profile_json "${PROFILE_DIR}")"

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":%s,"action":"hookup","dry_run":false,"mode":"%s","endpoint":"%s","kb_url":"%s","profile_dir":"%s","returncode":%d,"mtls_profile":%s,"aimee_native":%s}\n' \
      "$([[ "${rc}" -eq 0 ]] && echo true || echo false)" \
      "$(json_escape "${mode}")" \
      "$(json_escape "${endpoint}")" \
      "$(json_escape "${KB_URL}")" \
      "$(json_escape "${PROFILE_DIR}")" \
      "${rc}" \
      "${mtls_json}" \
      "${native_json}"
  else
    if [[ "${rc}" -eq 0 ]]; then
      log_info "hookup complete: mode=${mode} endpoint=${endpoint} profile=${PROFILE_DIR}"
    else
      log_err "hookup failed (rc=${rc}) for ${endpoint}"
    fi
  fi
  return "${rc}"
}

do_status() {
  local cli_bin server_bin embedded_bin web_bin
  cli_bin="$(resolve_aimee_cli)"
  server_bin="${BIN_DIR}/aimee-server"
  embedded_bin="${BIN_DIR}/aimee-embedded"
  web_bin="${BIN_DIR}/aimee-runtime-web"

  local cli_ok=false server_ok=false embedded_ok=false web_ok=false
  [[ -x "${cli_bin}" ]] && cli_ok=true
  [[ -x "${server_bin}" ]] && server_ok=true
  [[ -x "${embedded_bin}" ]] && embedded_ok=true
  [[ -x "${web_bin}" ]] && web_ok=true

  local svc_state="unknown"
  if command -v systemctl >/dev/null 2>&1; then
    svc_state="$(systemctl is-active "${UNIT_NAME}" 2>/dev/null || true)"
    [[ -z "${svc_state}" ]] && svc_state="inactive"
  fi

  local env_upstream="" env_upstream_prof="" env_base_path="${WEB_BASE_PATH}" env_web_bind="${WEB_BIND}" env_web_no_tls="${WEB_NO_TLS}" env_profile="embedded" env_proxy_secret=""
  if [[ -r "${ENV_FILE}" ]]; then
    env_upstream="$(sed -n 's/^AIMEE_UPSTREAM_URL=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    env_upstream_prof="$(sed -n 's/^AIMEE_UPSTREAM_PROFILE_DIR=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    env_proxy_secret="$(sed -n 's/^AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    local bp wb dp nt
    bp="$(sed -n 's/^AIMEE_WEB_BASE_PATH=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    wb="$(sed -n 's/^AIMEE_WEB_BIND=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    dp="$(sed -n 's/^AIMEE_DEPLOYMENT_PROFILE=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    nt="$(sed -n 's/^AIMEE_WEB_NO_TLS=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    [[ -n "${bp}" ]] && env_base_path="${bp}"
    [[ -n "${wb}" ]] && env_web_bind="${wb}"
    [[ -n "${dp}" ]] && env_profile="${dp}"
    [[ -n "${nt}" ]] && env_web_no_tls="${nt}"
  fi
  local eff_profile_dir="${PROFILE_DIR}"
  if [[ -n "${env_upstream_prof}" ]]; then
    eff_profile_dir="${env_upstream_prof}"
  fi

  local mem_bundle_ok=false mem_provisioned=false trusted_proxy_ok=false
  [[ -f /opt/aimee/memory/provision/prepare.py ]] && mem_bundle_ok=true
  [[ -f /opt/aims-memory/server/bin/launch-resource ]] && mem_provisioned=true
  [[ -n "${env_proxy_secret}" && -f "${env_proxy_secret}" ]] && trusted_proxy_ok=true

  local mtls_json
  mtls_json="$(verify_mtls_profile_json "${eff_profile_dir}")"

  local active_native_unit
  active_native_unit="$(resolve_native_service_unit)"
  local extras_json=""
  extras_json="$(run_embedded_configure_helper inspect \
    --prefix "${PREFIX}" \
    --home "${AIMEE_HOME_DIR}" \
    --aimee-native-root "${AIMEE_NATIVE_ROOT}" \
    --aimee-native-bin "${AIMEE_NATIVE_BIN}" \
    --native-service "${active_native_unit}" 2>/dev/null || true)"
  if [[ -z "${extras_json}" ]]; then
    local sdk_hdr_ok=false pkg_ok=false proxy_ok=false lib_ok=false
    [[ -f "${INCLUDE_CLIENT_DIR}/cli_client.h" ]] && sdk_hdr_ok=true
    [[ -f "${PKGCONFIG_DIR}/aimee-client.pc" ]] && pkg_ok=true
    [[ -f "${SYSTEMD_USER_DIR}/aimee-proxy.service" ]] && proxy_ok=true
    [[ -f "${LIB_DIR}/libaimee-client.so" ]] && lib_ok=true
    extras_json="$(printf '{"thin_client":{"cli_installed":%s,"cli_path":"%s","lib_installed":%s,"sdk_header_installed":%s,"pkgconfig_installed":%s,"proxy_unit_installed":%s},"local_llm":{"models_json_present":false,"default_agent":"","endpoint":"","model":""},"aimee_native":{"installed":false,"binary_path":"","version":"","root_dir":"%s","connected":false,"endpoint":"","thinclient_home":"","service":"%s","service_state":"unknown"}}' \
      "${cli_ok}" "$(json_escape "${cli_bin}")" "${lib_ok}" "${sdk_hdr_ok}" "${pkg_ok}" "${proxy_ok}" \
      "$(json_escape "${AIMEE_NATIVE_ROOT}")" "$(json_escape "${NATIVE_UNIT_NAME}")")"
  fi

  local health_ok=false
  if [[ -x "${BIN_DIR}/aimee-application-health" ]]; then
    if AIMEE_HOME="${AIMEE_HOME_DIR}" AIMEE_WEB_BIND="${env_web_bind}" AIMEE_WEB_NO_TLS="${env_web_no_tls}" \
      "${BIN_DIR}/aimee-application-health" >/dev/null 2>&1; then
      health_ok=true
    fi
  fi

  # Local standalone embedded nodes communicate directly over unix:<home>/aimee-http.sock
  # and do not require an mTLS thin-client profile; reflect that cleanly when unenrolled.
  if [[ -z "${env_upstream}" && "${mtls_json}" == *'"enrolled":false'* && "${extras_json}" == *'"transport": "unix"'* ]]; then
    mtls_json="$(printf '{"profile_dir":"%s","mode":"local_uds","required":false,"enrolled":false,"secure":true,"issues":[]}' "$(json_escape "${eff_profile_dir}")")"
  fi

  local upstream_proxied=false
  if [[ -n "${env_upstream}" && "${mtls_json}" == *'"enrolled":true'* ]]; then
    upstream_proxied=true
  fi

  if [[ "${JSON_OUT}" == "1" ]]; then
    local extras_fields="${extras_json#\{}"
    extras_fields="${extras_fields%\}}"
    printf '{"ok":true,"action":"status","profile":"%s","service":"%s","service_state":"%s","healthy":%s,"web_bind":"%s","web_base_path":"%s","trusted_proxy_auth":%s,"upstream_url":"%s","upstream_mode":"%s","upstream_proxied":%s,"aims_memory":{"bundle_installed":%s,"provisioned":%s},"binaries":{"aimee_embedded":%s,"aimee":%s,"aimee_server":%s,"aimee_runtime_web":%s},"mtls_profile":%s,%s}\n' \
      "$(json_escape "${env_profile}")" \
      "$(json_escape "${UNIT_NAME}")" \
      "$(json_escape "${svc_state}")" \
      "${health_ok}" \
      "$(json_escape "${env_web_bind}")" \
      "$(json_escape "${env_base_path}")" \
      "${trusted_proxy_ok}" \
      "$(json_escape "${env_upstream}")" \
      "$([[ -n "${env_upstream}" ]] && echo full_fat || echo standalone)" \
      "${upstream_proxied}" \
      "${mem_bundle_ok}" \
      "${mem_provisioned}" \
      "${embedded_ok}" \
      "${cli_ok}" \
      "${server_ok}" \
      "${web_ok}" \
      "${mtls_json}" \
      "${extras_fields}"
  else
    printf 'Aimee Embedded Status\n'
    printf '  Profile:      %s (%s)\n' "${env_profile}" "$([[ -n "${env_upstream}" ]] && echo "hooked up -> ${env_upstream}, proxied=${upstream_proxied}" || echo "standalone")"
    printf '  Service:      %s (%s)\n' "${UNIT_NAME}" "${svc_state}"
    printf '  Health:       %s\n' "${health_ok}"
    printf '  Web UI:       %s%s (trusted_proxy=%s)\n' "${env_web_bind}" "${env_base_path}/dashboard" "${trusted_proxy_ok}"
    printf '  aims-db:      bundle=%s provisioned=%s\n' "${mem_bundle_ok}" "${mem_provisioned}"
    printf '  Binaries:     aimee-embedded=%s aimee=%s aimee-server=%s aimee-runtime-web=%s\n' "${embedded_ok}" "${cli_ok}" "${server_ok}" "${web_ok}"
    printf '  Local UDS:    unix:%s/aimee-http.sock\n' "${AIMEE_HOME_DIR}"
    printf '  Thin Client:  sdk_header=%s pkgconfig=%s proxy_unit=%s\n' \
      "$([[ -f "${INCLUDE_CLIENT_DIR}/cli_client.h" ]] && echo true || echo false)" \
      "$([[ -f "${PKGCONFIG_DIR}/aimee-client.pc" ]] && echo true || echo false)" \
      "$([[ -f "${SYSTEMD_USER_DIR}/aimee-proxy.service" ]] && echo true || echo false)"
    printf '  mTLS Profile: %s\n' "${eff_profile_dir}"
    printf '  aimee-native: root=%s\n' "${AIMEE_NATIVE_ROOT}"
  fi
}

do_uninstall() {
  if [[ "${DRY_RUN}" == "1" ]]; then
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"uninstall","dry_run":true,"service":"%s","prefix":"%s","purge":%s}\n' \
        "$(json_escape "${UNIT_NAME}")" \
        "$(json_escape "${PREFIX}")" \
        "$([[ "${PURGE}" == "1" ]] && echo true || echo false)"
    else
      log_info "[dry-run] would stop/disable ${UNIT_NAME} and remove embedded files under ${PREFIX} (purge=${PURGE})"
    fi
    return 0
  fi

  require_root_if_live

  if [[ "${NO_SYSTEMD}" == "0" ]] && command -v systemctl >/dev/null 2>&1; then
    systemctl stop "${UNIT_NAME}" 2>/dev/null || true
    systemctl disable "${UNIT_NAME}" 2>/dev/null || true
    rm -f "${SYSTEMD_DIR}/${UNIT_NAME}"
    if [[ "${SMOOTHLLM_MODE}" == "0" ]]; then
      systemctl stop "${NATIVE_UNIT_NAME}" 2>/dev/null || true
      systemctl disable "${NATIVE_UNIT_NAME}" 2>/dev/null || true
      rm -f "${SYSTEMD_DIR}/${NATIVE_UNIT_NAME}"
    fi
    systemctl daemon-reload 2>/dev/null || true
  fi

  local b
  for b in \
    aimee-embedded \
    aimee \
    aimee-server \
    aimee-runtime-web \
    aimee-embedded-entrypoint \
    aimee-embedded-configure \
    aimee-embedded-install \
    aimee-server-entrypoint \
    aimee-application-health \
    aimee-memory-provision \
    aimee-memory-activate-account \
    runtime-web-lib.sh \
    optional-modules-lib.sh \
    startup-failure-lib.sh \
    plane-supervisor.sh \
    module-supervisor.sh; do
    rm -f "${BIN_DIR}/${b}"
  done
  rm -rf "${LIBEXEC_MODULES_DIR}" "${SHARE_WEB_DIR}" "${SHARE_EMBEDDED_DIR}" "${LIB_DIR}/aimee" \
    "${INCLUDE_CLIENT_DIR}" /opt/aimee/module-grants/embedded /opt/aimee/module-grants/embedded.modules
  rm -f "${LIB_DIR}/libaimee-client.so" "${PKGCONFIG_DIR}/aimee-client.pc" \
    "${SYSTEMD_USER_DIR}/aimee-proxy.service" /etc/pam.d/aimee
  if [[ "${BIN_DIR}" != "/usr/local/bin" && -f /usr/local/bin/aimee-server ]] && \
     grep -q '/opt/aims-memory/server/bin/aimee-server' /usr/local/bin/aimee-server 2>/dev/null; then
    rm -f /usr/local/bin/aimee-server
  fi

  if [[ "${PURGE}" == "1" ]]; then
    rm -f "${ENV_FILE}"
    rm -rf "${AIMEE_HOME_DIR}" /opt/aimee
    if [[ "${SMOOTHLLM_MODE}" == "0" ]]; then
      rm -f "${NATIVE_ENV_FILE}"
      rm -rf "${AIMEE_NATIVE_ROOT}"
    fi
  fi

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":true,"action":"uninstall","dry_run":false,"service":"%s","prefix":"%s","purge":%s}\n' \
      "$(json_escape "${UNIT_NAME}")" \
      "$(json_escape "${PREFIX}")" \
      "$([[ "${PURGE}" == "1" ]] && echo true || echo false)"
  else
    log_info "uninstalled aimee-embedded from ${PREFIX} (purge=${PURGE})"
  fi
}

do_install() {
  if [[ "${DRY_RUN}" == "1" ]]; then
    local src_desc="${IMAGE_REF}"
    [[ "${SOURCE_MODE}" == "tarball" ]] && src_desc="${TARBALL_SRC}"
    [[ "${SOURCE_MODE}" == "source" ]] && src_desc="${SOURCE_DIR}"
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"install","dry_run":true,"profile":"embedded","smoothllm":%s,"source_mode":"%s","source":"%s","prefix":"%s","stage_dir":"%s","service":"%s","env_file":"%s","home":"%s","web_bind":"%s","web_base_path":"%s","web_no_tls":%s,"api_port":%d,"upstream_url":"%s","kb_url":"%s","profile_dir":"%s","profile_owner":"%s","memory_provision":"%s","trusted_proxy_secret_file":"%s","no_ldconfig":%s,"full_thin_client":true,"auto_configure":%s,"auto_enroll":%s,"configure_native":%s,"aimee_native_root":"%s","llm_url":"%s"}\n' \
        "$([[ "${SMOOTHLLM_MODE}" == "1" ]] && echo true || echo false)" \
        "$(json_escape "${SOURCE_MODE}")" \
        "$(json_escape "${src_desc}")" \
        "$(json_escape "${PREFIX}")" \
        "$(json_escape "${STAGE_DIR}")" \
        "$(json_escape "${UNIT_NAME}")" \
        "$(json_escape "${ENV_FILE}")" \
        "$(json_escape "${AIMEE_HOME_DIR}")" \
        "$(json_escape "${WEB_BIND}")" \
        "$(json_escape "${WEB_BASE_PATH}")" \
        "$([[ "${WEB_NO_TLS}" == "1" ]] && echo true || echo false)" \
        "${API_PORT}" \
        "$(json_escape "${UPSTREAM_URL}")" \
        "$(json_escape "${KB_URL}")" \
        "$(json_escape "${PROFILE_DIR}")" \
        "$(json_escape "${PROFILE_OWNER}")" \
        "$(json_escape "${MEMORY_PROVISION}")" \
        "$(json_escape "${TRUSTED_PROXY_SECRET_FILE}")" \
        "$([[ "${NO_LDCONFIG}" == "1" ]] && echo true || echo false)" \
        "$([[ "${AUTO_CONFIGURE}" == "1" ]] && echo true || echo false)" \
        "$([[ "${AUTO_ENROLL}" == "1" ]] && echo true || echo false)" \
        "$([[ "${CONFIGURE_NATIVE}" == "1" ]] && echo true || echo false)" \
        "$(json_escape "${AIMEE_NATIVE_ROOT}")" \
        "$(json_escape "${LLM_URL}")"
    else
      log_info "[dry-run] install aimee-embedded (source=${SOURCE_MODE}:${src_desc} prefix=${PREFIX} service=${UNIT_NAME} web=${WEB_BIND}${WEB_BASE_PATH} smoothllm=${SMOOTHLLM_MODE} full_thin_client=true auto_configure=${AUTO_CONFIGURE} auto_enroll=${AUTO_ENROLL} aimee_native=${CONFIGURE_NATIVE})"
    fi
    return 0
  fi

  local dst_root=""
  if [[ -n "${STAGE_DIR}" ]]; then
    mkdir -p "${STAGE_DIR}"
    dst_root="${STAGE_DIR%/}"
  else
    require_root_if_live
    ensure_system_user_and_dirs
  fi

  case "${SOURCE_MODE}" in
    image)
      extract_from_oci_image "${IMAGE_REF}" "${dst_root}"
      ;;
    tarball)
      extract_from_tarball "${TARBALL_SRC}" "${dst_root}"
      ;;
    source)
      install_from_source "${SOURCE_DIR}" "${dst_root}"
      ;;
    *)
      log_err "unsupported source mode: ${SOURCE_MODE}"
      exit 2
      ;;
  esac

  if [[ -n "${STAGE_DIR}" ]]; then
    if [[ "${NO_SYSTEMD}" == "0" ]]; then
      render_systemd_unit "${dst_root}${SYSTEMD_DIR}/${UNIT_NAME}"
      if [[ "${SMOOTHLLM_MODE}" == "0" && -x "${dst_root}${BIN_DIR}/aimee-native" ]]; then
        render_native_systemd_unit "${dst_root}${SYSTEMD_DIR}/${NATIVE_UNIT_NAME}" "${BIN_DIR}/aimee-native"
      fi
    fi
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"install","staged":true,"stage_dir":"%s","prefix":"%s","service":"%s","smoothllm":%s,"full_thin_client":true}\n' \
        "$(json_escape "${dst_root}")" \
        "$(json_escape "${PREFIX}")" \
        "$(json_escape "${UNIT_NAME}")" \
        "$([[ "${SMOOTHLLM_MODE}" == "1" ]] && echo true || echo false)"
    else
      log_info "staged aimee-embedded tree into ${dst_root}"
    fi
    return 0
  fi

  # Live host finalization
  if [[ "${NO_LDCONFIG}" == "0" ]] && command -v ldconfig >/dev/null 2>&1; then
    ldconfig 2>/dev/null || true
  fi

  setup_local_postgres_if_requested
  write_embedded_env_file "${ENV_FILE}"

  # Pre-start idempotent config sync: seed aimee.yaml + discover local LLM into models.json
  if [[ "${AUTO_CONFIGURE}" == "1" ]]; then
    local pre_cmd=(
      configure
      --boot-sync
      --prefix "${PREFIX}"
      --home "${AIMEE_HOME_DIR}"
      --server-user "${AIMEE_USER}"
      --api-port "${API_PORT}"
    )
    [[ -n "${LLM_URL}" ]] && pre_cmd+=(--llm-url "${LLM_URL}")
    [[ -n "${LLM_MODEL}" ]] && pre_cmd+=(--llm-model "${LLM_MODEL}")
    [[ "${AUTO_PROBE}" == "0" ]] && pre_cmd+=(--no-probe)
    run_embedded_configure_helper "${pre_cmd[@]}" >/dev/null 2>&1 || true
  fi

  # Host memory provisioning is owned exclusively by aimee-embedded-entrypoint
  # (running under AIMEE_DEPLOYMENT_PROFILE=embedded with full embedder/synthesis
  # env after systemd stops any previous instance cleanly).

  if [[ "${NO_SYSTEMD}" == "0" ]]; then
    render_systemd_unit "${SYSTEMD_DIR}/${UNIT_NAME}"
    local resolved_native=""
    if [[ "${SMOOTHLLM_MODE}" == "0" && "${CONFIGURE_NATIVE}" == "1" ]]; then
      if [[ -x "${BIN_DIR}/aimee-native" ]]; then
        resolved_native="${BIN_DIR}/aimee-native"
      elif [[ -x /usr/bin/aimee-native ]]; then
        resolved_native="/usr/bin/aimee-native"
      elif [[ -x /usr/local/bin/aimee-native ]]; then
        resolved_native="/usr/local/bin/aimee-native"
      fi
      if [[ -n "${resolved_native}" ]]; then
        render_native_systemd_unit "${SYSTEMD_DIR}/${NATIVE_UNIT_NAME}" "${resolved_native}"
      fi
    fi
    if command -v systemctl >/dev/null 2>&1; then
      systemctl daemon-reload
      systemctl enable "${UNIT_NAME}" >/dev/null 2>&1 || true
      if [[ "${NO_START}" == "0" ]]; then
        systemctl restart "${UNIT_NAME}"
      fi
    fi
  fi

  local hookup_rc=0
  local auto_cfg_rc=0
  if [[ -n "${UPSTREAM_URL}" || "${INVITATION_STDIN}" == "1" ]]; then
    do_hookup || hookup_rc=$?
  elif [[ "${AUTO_CONFIGURE}" == "1" && "${NO_START}" == "0" && "${NO_SYSTEMD}" == "0" ]]; then
    # Auto-enroll local thin client against the newly started embedded server,
    # probe local Qdrant/embedder, and auto-connect aimee-native when installed.
    local saved_json="${JSON_OUT}"
    JSON_OUT=0
    do_configure >/dev/null 2>&1 || auto_cfg_rc=$?
    JSON_OUT="${saved_json}"
    if [[ "${CONFIGURE_NATIVE}" == "1" ]] && command -v systemctl >/dev/null 2>&1; then
      local active_native_unit
      active_native_unit="$(resolve_native_service_unit)"
      if [[ "${SMOOTHLLM_MODE}" == "0" && -f "${SYSTEMD_DIR}/${NATIVE_UNIT_NAME}" && -f "${NATIVE_ENV_FILE}" ]]; then
        systemctl enable "${NATIVE_UNIT_NAME}" >/dev/null 2>&1 || true
        systemctl restart "${NATIVE_UNIT_NAME}" >/dev/null 2>&1 || true
      elif systemctl is-active --quiet "${active_native_unit}" 2>/dev/null; then
        systemctl restart "${active_native_unit}" >/dev/null 2>&1 || true
      fi
    fi
  fi

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":%s,"action":"install","staged":false,"profile":"embedded","smoothllm":%s,"prefix":"%s","service":"%s","env_file":"%s","web_bind":"%s","web_base_path":"%s","upstream_url":"%s","hookup_rc":%d,"auto_configure_rc":%d,"full_thin_client":true}\n' \
      "$([[ "${hookup_rc}" -eq 0 ]] && echo true || echo false)" \
      "$([[ "${SMOOTHLLM_MODE}" == "1" ]] && echo true || echo false)" \
      "$(json_escape "${PREFIX}")" \
      "$(json_escape "${UNIT_NAME}")" \
      "$(json_escape "${ENV_FILE}")" \
      "$(json_escape "${WEB_BIND}")" \
      "$(json_escape "${WEB_BASE_PATH}")" \
      "$(json_escape "${UPSTREAM_URL}")" \
      "${hookup_rc}" \
      "${auto_cfg_rc}"
  else
    log_info "installed aimee-embedded (service=${UNIT_NAME}, web=${WEB_BIND}${WEB_BASE_PATH}/dashboard)"
  fi
  return "${hookup_rc}"
}

case "${ACTION}" in
  install)   do_install ;;
  configure) do_configure ;;
  hookup)    do_hookup ;;
  status)    do_status ;;
  uninstall) do_uninstall ;;
  *)
    log_err "unknown action: ${ACTION}"
    usage >&2
    exit 2
    ;;
esac
