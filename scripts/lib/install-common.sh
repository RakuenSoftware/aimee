#!/usr/bin/env bash
# Shared helpers for root user-space install.sh and update.sh.

if [ -t 1 ]; then
    BOLD='\033[1m'
    GREEN='\033[0;32m'
    YELLOW='\033[0;33m'
    RESET='\033[0m'
else
    BOLD='' GREEN='' YELLOW='' RESET=''
fi

info() { echo -e "${GREEN}>${RESET} $*"; }
warn() { echo -e "${YELLOW}!${RESET} $*"; }
bold() { echo -e "${BOLD}$*${RESET}"; }

# Stop a running aimee daemon before overwriting binaries. Prefer stopping the
# systemd user unit when active so systemd does not immediately respawn the
# process behind our back, then fall back to signalling remaining processes.
# Usage: aimee_stop_service <process_name> [timeout_secs] [signal_children=0|1]
aimee_stop_service() {
    local proc="$1"
    local timeout_secs="${2:-5}"
    local signal_children="${3:-0}"
    local unit="${proc}.service"

    if command -v systemctl >/dev/null 2>&1 &&
       systemctl --user is-active --quiet "$unit" 2>/dev/null; then
        info "Stopping $unit via systemd..."
        systemctl --user stop "$unit" 2>/dev/null || true
    fi

    pgrep -x "$proc" >/dev/null 2>&1 || return 0

    info "Stopping $proc..."
    local pids=""
    if [ "$signal_children" = "1" ]; then
        pids="$(pgrep -x "$proc" 2>/dev/null || true)"
    fi
    pkill -x "$proc" 2>/dev/null || true
    if [ -n "$pids" ]; then
        local spid
        for spid in $pids; do
            pkill -TERM -P "$spid" 2>/dev/null || true
        done
    fi

    local elapsed=0
    while [ "$elapsed" -lt "$timeout_secs" ]; do
        pgrep -x "$proc" >/dev/null 2>&1 || return 0
        sleep 1
        elapsed=$((elapsed + 1))
    done

    if pgrep -x "$proc" >/dev/null 2>&1; then
        warn "$proc did not exit gracefully, sending SIGKILL..."
        pkill -9 -x "$proc" 2>/dev/null || true
        sleep 1
    fi
}

# Install the shipped user-space binaries from a source checkout directory into
# install_dir and clean up retired binaries.
# Usage: aimee_install_shipped_binaries <source_dir> <install_dir>
aimee_install_shipped_binaries() {
    local src_dir="$1"
    local dst_dir="$2"

    mkdir -p "$dst_dir"
    rm -f "$dst_dir/aimee" "$dst_dir/aimee-server" \
          "$dst_dir/aimee-runtime-web" "$dst_dir/libaimee-client.so" \
          "$dst_dir/aimee-kb" "$dst_dir/aimee-kb-resolver"

    cp "$src_dir/aimee" "$dst_dir/aimee"
    cp "$src_dir/aimee-server" "$dst_dir/aimee-server"
    cp "$src_dir/aimee-kb" "$dst_dir/aimee-kb"
    chmod +x "$dst_dir/aimee" "$dst_dir/aimee-server" "$dst_dir/aimee-kb"

    if [ -f "$src_dir/aimee-kb-resolver" ]; then
        cp "$src_dir/aimee-kb-resolver" "$dst_dir/aimee-kb-resolver"
        chmod +x "$dst_dir/aimee-kb-resolver"
    fi

    if [ -f "$src_dir/aimee-runtime-web" ] && [ -f "$src_dir/libaimee-client.so" ]; then
        # The browser host links the shared thinclient SDK through its sibling
        # $ORIGIN lookup, including per-user installations outside ldconfig paths.
        cp "$src_dir/libaimee-client.so" "$dst_dir/libaimee-client.so"
        chmod +x "$dst_dir/libaimee-client.so"
        cp "$src_dir/aimee-runtime-web" "$dst_dir/aimee-runtime-web"
        chmod +x "$dst_dir/aimee-runtime-web"
    fi

    local legacy
    for legacy in "$dst_dir/aimee-mcp" "$dst_dir/aimem" "$dst_dir/aimee-worker" "$dst_dir/aimee-webchat"; do
        if [ -f "$legacy" ]; then
            info "Removing retired binary: $legacy"
            rm -f "$legacy"
        fi
    done
}
