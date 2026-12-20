#!/bin/sh
# Core readiness plus the explicitly enabled, bundled dashboard. Read-only.
set -eu
if [ "${AIMEE_INSTANCE_ROLE:-server}" = kb ]; then
    curl -fsS --max-time 4 http://127.0.0.1:8741/v1/health >/dev/null
    exit
fi
body=$(curl -sS --max-time 4 --unix-socket "${AIMEE_HOME:-/var/lib/aimee}/aimee-http.sock" http://localhost/v1/ready)
printf '%s' "$body" | grep -q '"ready":true'
case "$(printf '%s' "${AIMEE_RUNTIME_WEB_ENABLED:-1}" | tr 'A-Z' 'a-z')" in
    0|false|no|off) exit 0 ;;
esac
if command -v aimee-runtime-web >/dev/null 2>&1; then
    _web_bind="${AIMEE_WEB_BIND:-127.0.0.1:${AIMEE_WEBCHAT_PORT:-8443}}"
    case "$_web_bind" in
        :*) _web_bind="127.0.0.1${_web_bind}" ;;
        0.0.0.0:*) _web_bind="127.0.0.1:${_web_bind#0.0.0.0:}" ;;
        '[::]:'*) _web_bind="127.0.0.1:${_web_bind#'[::]:'}" ;;
    esac
    case "$(printf '%s' "${AIMEE_WEB_NO_TLS:-0}" | tr 'A-Z' 'a-z')" in
        1|true|yes|on)
            curl -fsS --max-time 2 -o /dev/null "http://${_web_bind}/login"
            ;;
        *)
            # The local browser has a deployment-owned certificate and redirects an
            # unauthenticated visitor to login. A listener with a failed Vault startup
            # cannot complete this TLS/HTTP check.
            curl -kfsS --max-time 2 -o /dev/null "https://${_web_bind}/"
            ;;
    esac
fi
