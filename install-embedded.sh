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
SETUP_LOCAL_POSTGRES=0
PURGE=0

SOURCE_MODE="image" # image | tarball | source
IMAGE_REF="${AIMEE_EMBEDDED_IMAGE:-ghcr.io/rakuensoftware/aimee:latest}"
TARBALL_SRC=""
TARBALL_SHA256=""
SOURCE_DIR=""
BUILD_DIR=""
MODULE_BUNDLE_DIR=""
MEMORY_BUNDLE_DIR=""
SPA_PATH=""
RUNTIME_WEB_BIN=""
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
HOOKUP_MODE="" # local | remote
PROFILE_DIR=""
PROFILE_OWNER=""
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
SET_API_PORT=0
SET_PROFILE_DIR=0
SET_PROFILE_OWNER=0
SET_NO_LDCONFIG=0

usage() {
  cat <<'EOF'
Usage:
  install-embedded.sh [install|hookup|status|uninstall] [options]

Subcommands:
  install     Install the aimee-embedded Linux runtime subset, systemd unit,
              env config, and (when --upstream-url is given) hook up to full-fat Aimee.
  hookup      Enroll/re-point the local thin-client mTLS profile and embedded
              upstream metadata to a local or remote full-fat Aimee authority.
  status      Inspect installed binaries, systemd state, embedded config, and
              mTLS client profile security (supports --json).
  uninstall   Stop/disable systemd service and remove installed embedded files
              (add --purge to also remove data/config directories).

Installation source options:
  --from-image <oci-ref>     Extract embedded subset from container image
                             (default: ghcr.io/rakuensoftware/aimee:latest)
  --from-tarball <path|url>  Install from a prebuilt aimee-embedded tarball
  --sha256 <hex>             Optional SHA-256 verification for --from-tarball
  --from-source <dir>        Stage from a local compiled Aimee source tree
  --build-dir <dir>          Optional CMake thin-client build dir (for --from-source)
  --module-bundle <dir>      Optional exported module bundle dir (for --from-source)
  --memory-bundle <dir>      Optional unpacked aims-memory bundle dir (for --from-source)
  --runtime-web-bin <path>   Optional compiled aimee-runtime-web binary (for --from-source)
  --spa <path>               Optional built frontend index.html (for --from-source)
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
    install|hookup|status|uninstall)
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
if [[ -n "${HOOKUP_MODE}" && "${HOOKUP_MODE}" != "local" && "${HOOKUP_MODE}" != "remote" ]]; then
  log_err "--mode must be 'local' or 'remote'"
  exit 2
fi

BIN_DIR="${PREFIX}/bin"
LIB_DIR="${PREFIX}/lib"
LIBEXEC_MODULES_DIR="${PREFIX}/libexec/aimee-modules"
SHARE_WEB_DIR="${PREFIX}/share/aimee-runtime-web"
SYSTEMD_DIR="/usr/lib/systemd/system"
if [[ "${PREFIX}" == "/usr/local" ]]; then
  SYSTEMD_DIR="/etc/systemd/system"
fi
UNIT_NAME="${SERVICE_NAME%.service}.service"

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

install_common_support_files() {
  local src_repo="$1"
  local dst_root="$2"

  mkdir -p \
    "${dst_root}${BIN_DIR}" \
    "${dst_root}${LIB_DIR}" \
    "${dst_root}${LIBEXEC_MODULES_DIR}" \
    "${dst_root}${SHARE_WEB_DIR}" \
    "${dst_root}/opt/aimee/defaults" \
    "${dst_root}/opt/aimee/module-grants" \
    "${dst_root}/etc/pam.d"

  # Entrypoints & POSIX helper libs
  local helper
  for helper in \
    runtime-web-lib.sh \
    optional-modules-lib.sh \
    startup-failure-lib.sh \
    plane-supervisor.sh \
    module-supervisor.sh \
    core-storage.sh; do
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

  mkdir -p "${tmp_extract}/usr/local/bin" "${tmp_extract}/usr/local/lib" \
    "${tmp_extract}/usr/local/libexec" "${tmp_extract}/usr/local/share" \
    "${tmp_extract}/opt/aimee" "${tmp_extract}/etc/pam.d"

  # Copy ONLY the embedded subset from the image
  local item
  for item in \
    /usr/local/bin/aimee \
    /usr/local/bin/aimee-server \
    /usr/local/bin/aimee-runtime-web \
    /usr/local/bin/aimee-server-entrypoint \
    /usr/local/bin/aimee-application-health \
    /usr/local/bin/aimee-memory-provision \
    /usr/local/bin/aimee-memory-activate-account \
    /usr/local/bin/runtime-web-lib.sh \
    /usr/local/bin/optional-modules-lib.sh \
    /usr/local/bin/startup-failure-lib.sh \
    /usr/local/bin/plane-supervisor.sh \
    /usr/local/bin/module-supervisor.sh \
    /usr/local/bin/core-storage.sh \
    /usr/local/lib/libaimee-client.so \
    /usr/local/lib/libsqlite3.so.0 \
    /usr/local/share/aimee-runtime-web \
    /usr/local/libexec/aimee-modules \
    /opt/aimee/module-grants \
    /opt/aimee/defaults/aimee.yaml \
    /opt/aimee/embedders.json \
    /opt/aimee/memory \
    /etc/pam.d/aimee; do
    "${engine}" cp "${cid}:${item}" "${tmp_extract}${item}" >/dev/null 2>&1 || true
  done

  mkdir -p \
    "${dst_root}${BIN_DIR}" \
    "${dst_root}${LIB_DIR}" \
    "${dst_root}${LIBEXEC_MODULES_DIR}" \
    "${dst_root}${SHARE_WEB_DIR}" \
    "${dst_root}/opt/aimee/defaults" \
    "${dst_root}/opt/aimee/module-grants" \
    "${dst_root}/etc/pam.d"

  # Core binaries
  local req_bin
  for req_bin in aimee aimee-server aimee-runtime-web; do
    if [[ ! -f "${tmp_extract}/usr/local/bin/${req_bin}" ]]; then
      log_err "image ${image} is missing required embedded binary /usr/local/bin/${req_bin}"
      exit 1
    fi
    install -m 0755 "${tmp_extract}/usr/local/bin/${req_bin}" "${dst_root}${BIN_DIR}/${req_bin}"
  done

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
    module-supervisor.sh \
    core-storage.sh; do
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

  # SPA
  if [[ -f "${tmp_extract}/usr/local/share/aimee-runtime-web/index.html" ]]; then
    install -m 0644 "${tmp_extract}/usr/local/share/aimee-runtime-web/index.html" "${dst_root}${SHARE_WEB_DIR}/index.html"
  fi

  # Required Go modules (filtering out excluded full-fat modules)
  if [[ -d "${tmp_extract}/usr/local/libexec/aimee-modules" ]]; then
    local mpath mbase mid
    for mpath in "${tmp_extract}/usr/local/libexec/aimee-modules"/aimee-module-*; do
      [[ -f "${mpath}" ]] || continue
      mbase="$(basename "${mpath}")"
      mid="${mbase#aimee-module-}"
      if is_excluded_module "${mid}"; then
        continue
      fi
      install -m 0755 "${mpath}" "${dst_root}${LIBEXEC_MODULES_DIR}/${mbase}"
    done
  fi

  # Optional memory bundle & defaults
  if [[ -f "${tmp_extract}/opt/aimee/defaults/aimee.yaml" ]]; then
    install -m 0644 "${tmp_extract}/opt/aimee/defaults/aimee.yaml" "${dst_root}/opt/aimee/defaults/aimee.yaml"
  fi
  if [[ -f "${tmp_extract}/opt/aimee/embedders.json" ]]; then
    install -m 0644 "${tmp_extract}/opt/aimee/embedders.json" "${dst_root}/opt/aimee/embedders.json"
  fi
  if [[ -d "${tmp_extract}/opt/aimee/memory" ]] && [[ -n "$(ls -A "${tmp_extract}/opt/aimee/memory" 2>/dev/null)" ]]; then
    mkdir -p "${dst_root}/opt/aimee/memory"
    cp -a "${tmp_extract}/opt/aimee/memory/." "${dst_root}/opt/aimee/memory/"
  fi
  if [[ -f "${tmp_extract}/etc/pam.d/aimee" ]]; then
    install -m 0644 "${tmp_extract}/etc/pam.d/aimee" "${dst_root}/etc/pam.d/aimee"
  fi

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

  mkdir -p \
    "${dst_root}${BIN_DIR}" \
    "${dst_root}${LIB_DIR}" \
    "${dst_root}${LIBEXEC_MODULES_DIR}" \
    "${dst_root}${SHARE_WEB_DIR}" \
    "${dst_root}/opt/aimee/defaults" \
    "${dst_root}/opt/aimee/module-grants" \
    "${dst_root}/etc/pam.d"

  local f base mid
  for f in "${src_prefix}/bin/"*; do
    [[ -f "$f" ]] || continue
    base="$(basename "$f")"
    local skip=0 ex
    for ex in "${EMBEDDED_EXCLUDED_BINS[@]}"; do
      [[ "$base" == "$ex" ]] && skip=1
    done
    [[ "$skip" == "1" ]] && continue
    install -m 0755 "$f" "${dst_root}${BIN_DIR}/${base}"
  done
  if [[ -d "${src_prefix}/lib" ]]; then
    cp -a "${src_prefix}/lib/." "${dst_root}${LIB_DIR}/"
  fi
  if [[ -d "${src_prefix}/libexec/aimee-modules" ]]; then
    for f in "${src_prefix}/libexec/aimee-modules"/aimee-module-*; do
      [[ -f "$f" ]] || continue
      base="$(basename "$f")"
      mid="${base#aimee-module-}"
      is_excluded_module "${mid}" && continue
      install -m 0755 "$f" "${dst_root}${LIBEXEC_MODULES_DIR}/${base}"
    done
  fi
  if [[ -f "${src_prefix}/share/aimee-runtime-web/index.html" ]]; then
    install -m 0644 "${src_prefix}/share/aimee-runtime-web/index.html" "${dst_root}${SHARE_WEB_DIR}/index.html"
  fi
  if [[ -d "${tmp_unpack}/opt/aimee/defaults" ]]; then
    cp -a "${tmp_unpack}/opt/aimee/defaults/." "${dst_root}/opt/aimee/defaults/"
  fi
  if [[ -f "${tmp_unpack}/opt/aimee/embedders.json" ]]; then
    install -m 0644 "${tmp_unpack}/opt/aimee/embedders.json" "${dst_root}/opt/aimee/embedders.json"
  fi
  if [[ -d "${tmp_unpack}/opt/aimee/memory" ]]; then
    mkdir -p "${dst_root}/opt/aimee/memory"
    cp -a "${tmp_unpack}/opt/aimee/memory/." "${dst_root}/opt/aimee/memory/"
  fi
  if [[ -f "${tmp_unpack}/etc/pam.d/aimee" ]]; then
    install -m 0644 "${tmp_unpack}/etc/pam.d/aimee" "${dst_root}/etc/pam.d/aimee"
  fi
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

  # Locate compiled thin CLI + libaimee-client.so
  local cli_bin="" cli_lib=""
  for cand in \
    "${BUILD_DIR}/aimee" \
    "${src_dir}/build/aimee" \
    "${src_dir}/src/aimee"; do
    if [[ -n "${cand}" && -x "${cand}" ]]; then
      cli_bin="${cand}"
      break
    fi
  done
  for cand in \
    "${BUILD_DIR}/libaimee-client.so" \
    "${src_dir}/build/libaimee-client.so"; do
    if [[ -n "${cand}" && -f "${cand}" ]]; then
      cli_lib="${cand}"
      break
    fi
  done
  if [[ -z "${cli_bin}" ]]; then
    log_err "compiled thin client binary 'aimee' not found under ${BUILD_DIR:-${src_dir}/build}"
    exit 1
  fi
  install -m 0755 "${cli_bin}" "${dst_root}${BIN_DIR}/aimee"
  if [[ -n "${cli_lib}" ]]; then
    install -m 0755 "${cli_lib}" "${dst_root}${LIB_DIR}/libaimee-client.so"
  fi

  # Locate compiled aimee-server
  local srv_bin=""
  for cand in \
    "${src_dir}/src/aimee-server" \
    "${BUILD_DIR}/aimee-server"; do
    if [[ -n "${cand}" && -x "${cand}" ]]; then
      srv_bin="${cand}"
      break
    fi
  done
  if [[ -z "${srv_bin}" ]]; then
    log_err "compiled 'aimee-server' binary not found under ${src_dir}/src"
    exit 1
  fi
  install -m 0755 "${srv_bin}" "${dst_root}${BIN_DIR}/aimee-server"

  # Locate compiled aimee-runtime-web + SPA
  local web_bin="${RUNTIME_WEB_BIN}"
  if [[ -z "${web_bin}" ]]; then
    for cand in \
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
    local mpath mbase mid
    for mpath in "${mb}/bin"/aimee-module-*; do
      [[ -f "${mpath}" ]] || continue
      mbase="$(basename "${mpath}")"
      mid="${mbase#aimee-module-}"
      is_excluded_module "${mid}" && continue
      install -m 0755 "${mpath}" "${dst_root}${LIBEXEC_MODULES_DIR}/${mbase}"
    done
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
write_embedded_env_file() {
  local target_file="$1"
  mkdir -p "$(dirname "${target_file}")"
  local tmp_file
  tmp_file="$(mktemp "$(dirname "${target_file}")/.aimee-env.XXXXXX")"

  # Preserve unrelated non-secret lines if file already exists, replacing managed keys
  if [[ -f "${target_file}" ]]; then
    grep -vE '^(AIMEE_DEPLOYMENT_PROFILE|AIMEE_WFE_ENGINE|AIMEE_MODULE_ROUNDTABLE|AIMEE_NO_TINI|AIMEE_HOME|AIMEE_MODULES_DIR|AIMEE_WEB_BIND|AIMEE_WEB_NO_TLS|AIMEE_WEB_BASE_PATH|AIMEE_UPSTREAM_URL|AIMEE_KB_API_URL|AIMEE_STORE_URL|AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE|AIMEE_WEB_TRUSTED_PROXY_USER_HEADER|AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER|AIMEE_MEMORY_PROVISION|AIMEE_MEMORY_ACCOUNTS|AIMEE_QDRANT_URL|EMBEDDER_URL|SYNTHESIS_ENDPOINT|SYNTHESIS_MODEL|AIMEE_MEMORY_TYPED_FACTS)=' \
      "${target_file}" > "${tmp_file}" 2>/dev/null || true
  fi

  {
    printf 'AIMEE_DEPLOYMENT_PROFILE=embedded\n'
    printf 'AIMEE_WFE_ENGINE=off\n'
    printf 'AIMEE_MODULE_ROUNDTABLE=off\n'
    printf 'AIMEE_NO_TINI=1\n'
    printf 'AIMEE_HOME=%s\n' "${AIMEE_HOME_DIR}"
    printf 'AIMEE_MODULES_DIR=%s\n' "${LIBEXEC_MODULES_DIR}"
    printf 'AIMEE_WEB_BIND=%s\n' "${WEB_BIND}"
    printf 'AIMEE_WEB_NO_TLS=%s\n' "${WEB_NO_TLS}"
    printf 'AIMEE_WEB_BASE_PATH=%s\n' "${WEB_BASE_PATH}"
    printf 'AIMEE_MEMORY_PROVISION=%s\n' "${MEMORY_PROVISION}"
    if [[ -n "${UPSTREAM_URL}" ]]; then
      printf 'AIMEE_UPSTREAM_URL=%s\n' "${UPSTREAM_URL}"
    fi
    if [[ -n "${KB_URL}" ]]; then
      printf 'AIMEE_KB_API_URL=%s\n' "${KB_URL}"
    fi
    if [[ -n "${STORE_URL}" ]]; then
      printf 'AIMEE_STORE_URL=%s\n' "${STORE_URL}"
    fi
    if [[ -n "${TRUSTED_PROXY_SECRET_FILE}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=%s\n' "${TRUSTED_PROXY_SECRET_FILE}"
    fi
    if [[ -n "${TRUSTED_PROXY_USER_HEADER}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_USER_HEADER=%s\n' "${TRUSTED_PROXY_USER_HEADER}"
    fi
    if [[ -n "${TRUSTED_PROXY_ADMIN_USER}" ]]; then
      printf 'AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER=%s\n' "${TRUSTED_PROXY_ADMIN_USER}"
    fi
    if [[ -n "${MEMORY_ACCOUNTS}" ]]; then
      printf 'AIMEE_MEMORY_ACCOUNTS=%s\n' "${MEMORY_ACCOUNTS}"
    fi
    if [[ -n "${QDRANT_URL}" ]]; then
      printf 'AIMEE_QDRANT_URL=%s\n' "${QDRANT_URL}"
    fi
    if [[ -n "${EMBEDDER_URL}" ]]; then
      printf 'EMBEDDER_URL=%s\n' "${EMBEDDER_URL}"
    fi
    if [[ -n "${SYNTHESIS_ENDPOINT}" ]]; then
      printf 'SYNTHESIS_ENDPOINT=%s\n' "${SYNTHESIS_ENDPOINT}"
    fi
    if [[ -n "${SYNTHESIS_MODEL}" ]]; then
      printf 'SYNTHESIS_MODEL=%s\n' "${SYNTHESIS_MODEL}"
      printf 'AIMEE_MEMORY_TYPED_FACTS=on\n'
    fi
  } >> "${tmp_file}"

  chmod 0640 "${tmp_file}"
  mv -f "${tmp_file}" "${target_file}"
}

ensure_system_user_and_dirs() {
  if ! id -u "${AIMEE_USER}" >/dev/null 2>&1; then
    useradd --system --user-group --home-dir "${AIMEE_HOME_DIR}" --create-home \
      --shell /usr/sbin/nologin "${AIMEE_USER}"
  fi
  install -d -m 0750 -o "${AIMEE_USER}" -g "${AIMEE_USER}" "${AIMEE_HOME_DIR}"
  install -d -m 0755 -o "${AIMEE_USER}" -g "${AIMEE_USER}" /opt/aims-memory
  install -d -m 0750 -o "${AIMEE_USER}" -g "${AIMEE_USER}" /run/aimee
}

setup_local_postgres_if_requested() {
  [[ "${SETUP_LOCAL_POSTGRES}" == "1" ]] || return 0
  [[ "${SKIP_POSTGRES}" == "1" ]] && return 0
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
  local rc=0
  if [[ -n "${token}" ]]; then
    printf '%s\n' "${token}" | AIMEE_HOME="${PROFILE_DIR}" "${cli_bin}" remote set "${endpoint}" --token-stdin >/dev/null || rc=$?
    token=""
    if [[ "${rc}" -eq 0 ]]; then
      # Mint an individual bearer + client certificate without revoking other clients.
      AIMEE_HOME="${PROFILE_DIR}" "${cli_bin}" remote enroll >/dev/null 2>&1 || true
    fi
  else
    # Local mode without explicit token: pin/verify TLS and enroll if already authorized
    AIMEE_HOME="${PROFILE_DIR}" "${cli_bin}" remote set "${endpoint}" >/dev/null || rc=$?
  fi

  fix_profile_permissions "${PROFILE_DIR}"

  # Update non-secret upstream metadata in ENV_FILE when writable or root
  if [[ -w "$(dirname "${ENV_FILE}")" || "$(id -u)" -eq 0 ]]; then
    if [[ "${mode}" == "remote" ]]; then
      UPSTREAM_URL="${endpoint}"
    else
      UPSTREAM_URL=""
    fi
    write_embedded_env_file "${ENV_FILE}"
    if [[ "${RELOAD_SERVICE}" == "1" && "${NO_SYSTEMD}" == "0" ]] && command -v systemctl >/dev/null 2>&1; then
      if systemctl is-active --quiet "${UNIT_NAME}" 2>/dev/null; then
        systemctl restart "${UNIT_NAME}" >/dev/null 2>&1 || true
      fi
    fi
  fi

  local mtls_json
  mtls_json="$(verify_mtls_profile_json "${PROFILE_DIR}")"

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":%s,"action":"hookup","dry_run":false,"mode":"%s","endpoint":"%s","kb_url":"%s","profile_dir":"%s","returncode":%d,"mtls_profile":%s}\n' \
      "$([[ "${rc}" -eq 0 ]] && echo true || echo false)" \
      "$(json_escape "${mode}")" \
      "$(json_escape "${endpoint}")" \
      "$(json_escape "${KB_URL}")" \
      "$(json_escape "${PROFILE_DIR}")" \
      "${rc}" \
      "${mtls_json}"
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
  local cli_bin server_bin web_bin
  cli_bin="$(resolve_aimee_cli)"
  server_bin="${BIN_DIR}/aimee-server"
  web_bin="${BIN_DIR}/aimee-runtime-web"

  local cli_ok=false server_ok=false web_ok=false
  [[ -x "${cli_bin}" ]] && cli_ok=true
  [[ -x "${server_bin}" ]] && server_ok=true
  [[ -x "${web_bin}" ]] && web_ok=true

  local svc_state="unknown"
  if command -v systemctl >/dev/null 2>&1; then
    svc_state="$(systemctl is-active "${UNIT_NAME}" 2>/dev/null || true)"
    [[ -z "${svc_state}" ]] && svc_state="inactive"
  fi

  local env_upstream="" env_base_path="${WEB_BASE_PATH}" env_web_bind="${WEB_BIND}" env_profile="embedded" env_proxy_secret=""
  if [[ -r "${ENV_FILE}" ]]; then
    env_upstream="$(sed -n 's/^AIMEE_UPSTREAM_URL=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    env_proxy_secret="$(sed -n 's/^AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    local bp wb dp
    bp="$(sed -n 's/^AIMEE_WEB_BASE_PATH=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    wb="$(sed -n 's/^AIMEE_WEB_BIND=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    dp="$(sed -n 's/^AIMEE_DEPLOYMENT_PROFILE=//p' "${ENV_FILE}" | tail -n 1 | tr -d '"')"
    [[ -n "${bp}" ]] && env_base_path="${bp}"
    [[ -n "${wb}" ]] && env_web_bind="${wb}"
    [[ -n "${dp}" ]] && env_profile="${dp}"
  fi

  local mem_bundle_ok=false mem_provisioned=false trusted_proxy_ok=false
  [[ -f /opt/aimee/memory/provision/prepare.py ]] && mem_bundle_ok=true
  [[ -f /opt/aims-memory/server/bin/launch-resource ]] && mem_provisioned=true
  [[ -n "${env_proxy_secret}" && -f "${env_proxy_secret}" ]] && trusted_proxy_ok=true

  local mtls_json
  mtls_json="$(verify_mtls_profile_json "${PROFILE_DIR}")"

  local health_ok=false
  if [[ -x "${BIN_DIR}/aimee-application-health" ]]; then
    if AIMEE_HOME="${AIMEE_HOME_DIR}" AIMEE_WEB_BIND="${env_web_bind}" AIMEE_WEB_NO_TLS="${WEB_NO_TLS}" \
      "${BIN_DIR}/aimee-application-health" >/dev/null 2>&1; then
      health_ok=true
    fi
  fi

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":true,"action":"status","profile":"%s","service":"%s","service_state":"%s","healthy":%s,"web_bind":"%s","web_base_path":"%s","trusted_proxy_auth":%s,"upstream_url":"%s","upstream_mode":"%s","aims_memory":{"bundle_installed":%s,"provisioned":%s},"binaries":{"aimee":%s,"aimee_server":%s,"aimee_runtime_web":%s},"mtls_profile":%s}\n' \
      "$(json_escape "${env_profile}")" \
      "$(json_escape "${UNIT_NAME}")" \
      "$(json_escape "${svc_state}")" \
      "${health_ok}" \
      "$(json_escape "${env_web_bind}")" \
      "$(json_escape "${env_base_path}")" \
      "${trusted_proxy_ok}" \
      "$(json_escape "${env_upstream}")" \
      "$([[ -n "${env_upstream}" ]] && echo full_fat || echo standalone)" \
      "${mem_bundle_ok}" \
      "${mem_provisioned}" \
      "${cli_ok}" \
      "${server_ok}" \
      "${web_ok}" \
      "${mtls_json}"
  else
    printf 'Aimee Embedded Status\n'
    printf '  Profile:      %s (%s)\n' "${env_profile}" "$([[ -n "${env_upstream}" ]] && echo "hooked up -> ${env_upstream}" || echo "standalone")"
    printf '  Service:      %s (%s)\n' "${UNIT_NAME}" "${svc_state}"
    printf '  Health:       %s\n' "${health_ok}"
    printf '  Web UI:       %s%s (trusted_proxy=%s)\n' "${env_web_bind}" "${env_base_path}/dashboard" "${trusted_proxy_ok}"
    printf '  aims-db:      bundle=%s provisioned=%s\n' "${mem_bundle_ok}" "${mem_provisioned}"
    printf '  Binaries:     aimee=%s aimee-server=%s aimee-runtime-web=%s\n' "${cli_ok}" "${server_ok}" "${web_ok}"
    printf '  mTLS Profile: %s\n' "${PROFILE_DIR}"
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
    systemctl daemon-reload 2>/dev/null || true
  fi

  local b
  for b in \
    aimee \
    aimee-server \
    aimee-runtime-web \
    aimee-embedded-entrypoint \
    aimee-embedded-install \
    aimee-server-entrypoint \
    aimee-application-health \
    aimee-memory-provision \
    aimee-memory-activate-account \
    runtime-web-lib.sh \
    optional-modules-lib.sh \
    startup-failure-lib.sh \
    plane-supervisor.sh \
    module-supervisor.sh \
    core-storage.sh; do
    rm -f "${BIN_DIR}/${b}"
  done
  rm -rf "${LIBEXEC_MODULES_DIR}" "${SHARE_WEB_DIR}" "${LIB_DIR}/aimee" /opt/aimee/module-grants/embedded /opt/aimee/module-grants/embedded.modules
  rm -f "${LIB_DIR}/libaimee-client.so" /etc/pam.d/aimee

  if [[ "${PURGE}" == "1" ]]; then
    rm -f "${ENV_FILE}"
    rm -rf "${AIMEE_HOME_DIR}" /opt/aimee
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
      printf '{"ok":true,"action":"install","dry_run":true,"profile":"embedded","smoothllm":%s,"source_mode":"%s","source":"%s","prefix":"%s","stage_dir":"%s","service":"%s","env_file":"%s","home":"%s","web_bind":"%s","web_base_path":"%s","web_no_tls":%s,"api_port":%d,"upstream_url":"%s","kb_url":"%s","profile_dir":"%s","profile_owner":"%s","memory_provision":"%s","trusted_proxy_secret_file":"%s","no_ldconfig":%s}\n' \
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
        "$([[ "${NO_LDCONFIG}" == "1" ]] && echo true || echo false)"
    else
      log_info "[dry-run] install aimee-embedded (source=${SOURCE_MODE}:${src_desc} prefix=${PREFIX} service=${UNIT_NAME} web=${WEB_BIND}${WEB_BASE_PATH} smoothllm=${SMOOTHLLM_MODE})"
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
    fi
    if [[ "${JSON_OUT}" == "1" ]]; then
      printf '{"ok":true,"action":"install","staged":true,"stage_dir":"%s","prefix":"%s","service":"%s","smoothllm":%s}\n' \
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

  # Provision aims-db + Aimee native memory ahead of service startup when bundled.
  if [[ "${MEMORY_PROVISION}" != "off" && -x "${BIN_DIR}/aimee-memory-provision" && -f /opt/aimee/memory/provision/prepare.py ]]; then
    local prov_accounts="${MEMORY_ACCOUNTS}"
    if [[ -z "${prov_accounts}" && -n "${TRUSTED_PROXY_SECRET_FILE}" ]]; then
      prov_accounts="aimee,${TRUSTED_PROXY_ADMIN_USER:-admin}"
    fi
    AIMEE_HOME="${AIMEE_HOME_DIR}" \
    AIMEE_RESOURCE_BINARY="${BIN_DIR}/aimee-server" \
    AIMEE_MODULE_MANIFEST="/opt/aimee/module-grants/embedded.modules" \
    AIMEE_MODULE_GRANT_SRC="/opt/aimee/module-grants/embedded" \
    AIMEE_MEMORY_PROVISION="${MEMORY_PROVISION}" \
    AIMEE_MEMORY_ACCOUNTS="${prov_accounts}" \
    AIMEE_QDRANT_URL="${QDRANT_URL}" \
    SYNTHESIS_ENDPOINT="${SYNTHESIS_ENDPOINT}" \
    SYNTHESIS_MODEL="${SYNTHESIS_MODEL}" \
      "${BIN_DIR}/aimee-memory-provision" </dev/null || log_info "warning: initial aims-db provisioning deferred to service startup"
  fi

  if [[ "${NO_SYSTEMD}" == "0" ]]; then
    render_systemd_unit "${SYSTEMD_DIR}/${UNIT_NAME}"
    if command -v systemctl >/dev/null 2>&1; then
      systemctl daemon-reload
      systemctl enable "${UNIT_NAME}" >/dev/null 2>&1 || true
      if [[ "${NO_START}" == "0" ]]; then
        systemctl restart "${UNIT_NAME}"
      fi
    fi
  fi

  local hookup_rc=0
  if [[ -n "${UPSTREAM_URL}" || "${INVITATION_STDIN}" == "1" ]]; then
    do_hookup || hookup_rc=$?
  fi

  if [[ "${JSON_OUT}" == "1" ]]; then
    printf '{"ok":%s,"action":"install","staged":false,"profile":"embedded","smoothllm":%s,"prefix":"%s","service":"%s","env_file":"%s","web_bind":"%s","web_base_path":"%s","upstream_url":"%s","hookup_rc":%d}\n' \
      "$([[ "${hookup_rc}" -eq 0 ]] && echo true || echo false)" \
      "$([[ "${SMOOTHLLM_MODE}" == "1" ]] && echo true || echo false)" \
      "$(json_escape "${PREFIX}")" \
      "$(json_escape "${UNIT_NAME}")" \
      "$(json_escape "${ENV_FILE}")" \
      "$(json_escape "${WEB_BIND}")" \
      "$(json_escape "${WEB_BASE_PATH}")" \
      "$(json_escape "${UPSTREAM_URL}")" \
      "${hookup_rc}"
  else
    log_info "installed aimee-embedded (service=${UNIT_NAME}, web=${WEB_BIND}${WEB_BASE_PATH}/dashboard)"
  fi
  return "${hookup_rc}"
}

case "${ACTION}" in
  install)   do_install ;;
  hookup)    do_hookup ;;
  status)    do_status ;;
  uninstall) do_uninstall ;;
  *)
    log_err "unknown action: ${ACTION}"
    usage >&2
    exit 2
    ;;
esac
