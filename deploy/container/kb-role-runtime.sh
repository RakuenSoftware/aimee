#!/bin/sh
# KB composition resource host. Shared entrypoint already validated identity,
# ingested Vault inputs and unlocked the standardized PostgreSQL service.
set -eu
ulimit -c 0 2>/dev/null || true
ulimit -s 65536 2>/dev/null || true
: "${AIMEE_HOME:?}"
export AIMEE_MODULE_BUS_SOCKET="${AIMEE_MODULE_BUS_SOCKET:-$AIMEE_HOME/kb-module-bus.sock}"
export AIMEE_EGRESS_CREDENTIAL_HELPER=/usr/local/bin/aimee-server
. /usr/local/bin/optional-modules-lib.sh
# >>> kb-module-grant-seeding
AIMEE_MODULE_GRANT_SRC="${AIMEE_MODULE_GRANT_SRC:-/opt/aimee/module-grants/kb}"
mkdir -p "$AIMEE_HOME/modules.d/kb/.seeded"
# Published grants predate seed records and later PostgreSQL/session and memory/read stages.
# Match its entire policy, and never treat a changed recorded grant as a default.
kb_historical_grant() {
    [ ! -e "$3" ] || return 1
    case "${1##*/}:$(grep '^serve=' "$1" || true)" in
        memory.grant:serve=5889,5890,5891,5892,5893,5894|postgres.grant:serve=11265,11266) ;;
        *) return 1 ;;
    esac
    [ "$(sed '/^serve=/d' "$1")" = "$(sed '/^serve=/d' "$2")" ]
}
kb_grant_matches_record() {
    [ -r "$2" ] || return 1
    _rec=""
    IFS= read -r _rec < "$2" 2>/dev/null || return 1
    set -- $(sha256sum "$1")
    [ "${1:-}" = "$_rec" ]
}
for source in "$AIMEE_MODULE_GRANT_SRC"/*.grant; do
    [ -f "$source" ] || continue
    name=${source##*/}
    dest="$AIMEE_HOME/modules.d/kb/$name"
    record="$AIMEE_HOME/modules.d/kb/.seeded/$name.sha256"
    if [ -e "$dest" ] && cmp -s "$source" "$dest"; then
        if [ ! -r "$record" ]; then
            set -- $(sha256sum "$dest")
            printf '%s\n' "$1" > "$record"
            chmod 0600 "$record"
        fi
        continue
    fi
    if [ ! -e "$dest" ] ||
       kb_grant_matches_record "$dest" "$record" ||
       kb_historical_grant "$dest" "$source" "$record"; then
        cp "$source" "$dest"
        chmod 0600 "$dest"
        set -- $(sha256sum "$dest")
        printf '%s\n' "$1" > "$record"
        chmod 0600 "$record"
    else
        printf '[kb-entrypoint] preserving operator policy in %s; it differs from the shipped grant\n' "$dest" >&2
    fi
done
# Principal 29 was the retired KbStore process. Its executable is no longer in
# either composition, and leaving the old grant active prevents bus startup.
# Preserve the exact policy outside the active directory, including operator
# edits; never transfer any of its capabilities to PostgreSQL.
for obsolete in "$AIMEE_HOME"/modules.d/kb/*.grant; do
    [ -f "$obsolete" ] || continue
    _pclass=""
    _pref=""
    while IFS= read -r _gline; do
        case "$_gline" in
            principal_class=*) _pclass=${_gline#principal_class=} ;;
            principal_ref=*) _pref=${_gline#principal_ref=} ;;
        esac
    done < "$obsolete"
    [ "$_pclass" = 1 ] && [ "$_pref" = 29 ] || continue
    retired="$AIMEE_HOME/modules.d/kb/.retired"
    mkdir -p "$retired"
    chmod 0700 "$retired"
    set -- $(sha256sum "$obsolete")
    digest=$1
    mv "$obsolete" "$retired/${obsolete##*/}.$digest.retired"
    printf '[kb-entrypoint] archived grant for retired database principal 29\n' >&2
done
# <<< kb-module-grant-seeding
manifest=$(apply_optional_modules kb "${AIMEE_MODULE_MANIFEST:-/opt/aimee/module-grants/kb.modules}" "$AIMEE_HOME")
module-supervisor.sh kb "$AIMEE_MODULE_BUS_SOCKET" "$manifest" &
modules=$!
aimee-kb --http-port="${AIMEE_KB_HTTP_PORT:-8741}" &
resource=$!
stop() {
    trap - TERM INT HUP
    kill -TERM "$resource" "$modules" 2>/dev/null || true
    attempts=0
    while { kill -0 "$resource" 2>/dev/null || kill -0 "$modules" 2>/dev/null; } && [ "$attempts" -lt 100 ]; do
        sleep 0.1
        attempts=$((attempts + 1))
    done
    kill -KILL "$resource" "$modules" 2>/dev/null || true
    wait "$resource" 2>/dev/null || true
    wait "$modules" 2>/dev/null || true
}
trap 'stop; exit 0' TERM INT HUP
# Sleep until a child exits: a trapped SIGCHLD ends the wait on the timer at
# once, and the timer only bounds an exit between the check and the wait.
trap ':' CHLD
while kill -0 "$resource" 2>/dev/null && kill -0 "$modules" 2>/dev/null; do
    sleep 60 &
    timer=$!
    wait "$timer" 2>/dev/null || true
    kill "$timer" 2>/dev/null || true
    wait "$timer" 2>/dev/null || true
done
trap - CHLD
status=0
if ! kill -0 "$resource" 2>/dev/null; then wait "$resource" || status=$?; else status=1; fi
stop
exit "$status"
