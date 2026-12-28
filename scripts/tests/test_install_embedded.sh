#!/usr/bin/env bash
# Automated regression tests for install-embedded.sh, aimee-embedded-entrypoint,
# and scripts/package-embedded-tarball.sh.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INSTALLER="${ROOT_DIR}/install-embedded.sh"
PACKAGER="${ROOT_DIR}/scripts/package-embedded-tarball.sh"
ENTRYPOINT="${ROOT_DIR}/deploy/embedded/aimee-embedded-entrypoint"

PASS=0
FAIL=0

pass() {
  PASS=$((PASS + 1))
  printf 'PASS: %s\n' "$1"
}

fail() {
  FAIL=$((FAIL + 1))
  printf 'FAIL: %s\n' "$1" >&2
}

assert_eq() {
  local want="$1" got="$2" msg="$3"
  if [[ "$want" == "$got" ]]; then
    pass "$msg"
  else
    fail "$msg (want='$want', got='$got')"
  fi
}

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

# 1. Syntax checks
bash -n "${INSTALLER}" && pass "install-embedded.sh bash -n" || fail "install-embedded.sh bash -n"
bash -n "${PACKAGER}" && pass "package-embedded-tarball.sh bash -n" || fail "package-embedded-tarball.sh bash -n"
sh -n "${ENTRYPOINT}" && pass "aimee-embedded-entrypoint sh -n" || fail "aimee-embedded-entrypoint sh -n"
sh -n "${ROOT_DIR}/deploy/container/server-entrypoint.sh" && pass "server-entrypoint.sh sh -n" || fail "server-entrypoint.sh sh -n"
sh -n "${ROOT_DIR}/deploy/container/application-health.sh" && pass "application-health.sh sh -n" || fail "application-health.sh sh -n"

# 2. Dry-run JSON plan (default standalone vs --smoothllm preset)
plan_default="$(bash "${INSTALLER}" install --plan-only --json --from-image ghcr.io/rakuensoftware/aimee:testing)"
python3 - "$plan_default" <<'PY' && pass "default install --plan-only --json contract" || fail "default install --plan-only --json contract"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["dry_run"] is True
assert d["profile"] == "embedded"
assert d["smoothllm"] is False
assert d["prefix"] == "/usr/local"
assert d["service"] == "aimee-embedded.service"
assert d["web_bind"] == "127.0.0.1:8444"
assert d["web_base_path"] == "/aimee-app"
assert d["web_no_tls"] is True
PY

plan_smoothllm="$(bash "${INSTALLER}" install --smoothllm --plan-only --json --upstream-url https://aimee.lan:8743)"
python3 - "$plan_smoothllm" <<'PY' && pass "--smoothllm preset --plan-only --json contract" || fail "--smoothllm preset --plan-only --json contract"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["smoothllm"] is True
assert d["prefix"] == "/usr"
assert d["service"] == "smoothllm-aimee-server.service"
assert d["env_file"] == "/etc/default/smoothllm-aimee-server"
assert d["profile_dir"] == "/var/lib/smoothllm/aimee-client"
assert d["profile_owner"] == "smoothllm-aimee-native:smoothllm-aimee-native"
assert d["upstream_url"] == "https://aimee.lan:8743"
assert d["no_ldconfig"] is True
PY

# 3. Stage from mock source tree + verify subset inclusion & full-fat exclusion + grant path rewriting
MOCK_SRC="${TMP_DIR}/mock-src"
MOCK_BUILD="${TMP_DIR}/mock-build"
MOCK_MODS="${TMP_DIR}/mock-mods"
STAGE_OUT="${TMP_DIR}/stage-smoothllm"
mkdir -p \
  "${MOCK_SRC}/src" \
  "${MOCK_SRC}/src/headers" \
  "${MOCK_SRC}/runtime-web" \
  "${MOCK_SRC}/frontend/dist" \
  "${MOCK_SRC}/deploy/container" \
  "${MOCK_SRC}/deploy/embedded" \
  "${MOCK_SRC}/scripts" \
  "${MOCK_BUILD}" \
  "${MOCK_MODS}/bin" \
  "${MOCK_MODS}/grants/server"

cp "${ROOT_DIR}/install-embedded.sh" "${MOCK_SRC}/install-embedded.sh"
cp "${ROOT_DIR}/deploy/embedded/aimee-embedded-entrypoint" "${MOCK_SRC}/deploy/embedded/"
cp "${ROOT_DIR}/deploy/embedded/aimee-embedded-configure.py" "${MOCK_SRC}/deploy/embedded/"
cp "${ROOT_DIR}/deploy/embedded/aimee-proxy.service" "${MOCK_SRC}/deploy/embedded/"
cp "${ROOT_DIR}/deploy/embedded/aimee-native.service" "${MOCK_SRC}/deploy/embedded/"
cp "${ROOT_DIR}/src/headers/cli_client.h" "${MOCK_SRC}/src/headers/"
cp "${ROOT_DIR}/deploy/container/"*.sh "${MOCK_SRC}/deploy/container/"
cp "${ROOT_DIR}/deploy/container/aimee-server.yaml" "${MOCK_SRC}/deploy/container/"
cp "${ROOT_DIR}/deploy/container/pam.d-aimee" "${MOCK_SRC}/deploy/container/"
cp "${ROOT_DIR}/deploy/container/memory-provision.py" "${MOCK_SRC}/deploy/container/"
cp "${ROOT_DIR}/deploy/container/memory-account-activate.py" "${MOCK_SRC}/deploy/container/"
cp "${ROOT_DIR}/scripts/embedders.json" "${MOCK_SRC}/scripts/"
mkdir -p "${MOCK_SRC}/src/modules" "${MOCK_SRC}/tests/baselines/modules"
cp "${ROOT_DIR}/src/modules/process-contracts.json" "${MOCK_SRC}/src/modules/"
cp "${ROOT_DIR}/tests/baselines/modules/canonical-inventory.yaml" "${MOCK_SRC}/tests/baselines/modules/"

MOCK_MEM="${TMP_DIR}/mock-memory-bundle"
mkdir -p "${MOCK_MEM}/bin" "${MOCK_MEM}/provision"
printf '#!/bin/sh\necho db\n' > "${MOCK_MEM}/bin/aims-db-module"
printf '#!/bin/sh\necho mem\n' > "${MOCK_MEM}/bin/aimee-memory-module"
printf '#!/usr/bin/env python3\nprint("ok")\n' > "${MOCK_MEM}/provision/prepare.py"
chmod 0755 "${MOCK_MEM}/bin/aims-db-module" "${MOCK_MEM}/bin/aimee-memory-module" "${MOCK_MEM}/provision/prepare.py"
printf '{"schema_version":1,"platform":"linux-amd64"}\n' > "${MOCK_MEM}/MANIFEST.json"

for fake_bin in \
  "${MOCK_SRC}/aimee-embedded" \
  "${MOCK_SRC}/runtime-web/aimee-runtime-web" \
  "${MOCK_MODS}/bin/aimee-module-server" \
  "${MOCK_MODS}/bin/aimee-module-config" \
  "${MOCK_MODS}/bin/aimee-module-postgres" \
  "${MOCK_MODS}/bin/aimee-module-roundtable" \
  "${MOCK_MODS}/bin/aimee-module-kb-synthesis"; do
  printf '#!/bin/sh\necho ok\n' > "${fake_bin}"
  chmod 0755 "${fake_bin}"
done
printf 'fake-so' > "${MOCK_BUILD}/libaimee-client.so"
printf '<!doctype html><html></html>\n' > "${MOCK_SRC}/frontend/dist/index.html"

cat > "${MOCK_MODS}/server.modules" <<'EOF'
server	/usr/local/libexec/aimee-modules/aimee-module-server
config	/usr/local/libexec/aimee-modules/aimee-module-config
postgres	/usr/local/libexec/aimee-modules/aimee-module-postgres
roundtable	/usr/local/libexec/aimee-modules/aimee-module-roundtable
EOF

cat > "${MOCK_MODS}/grants/server/config.grant" <<'EOF'
version=1
principal_class=module
principal_ref=config
uid=self
executable=/usr/local/libexec/aimee-modules/aimee-module-config
serve=100
EOF

cat > "${MOCK_MODS}/grants/server/roundtable.grant" <<'EOF'
version=1
principal_class=module
principal_ref=roundtable
uid=self
executable=/usr/local/libexec/aimee-modules/aimee-module-roundtable
serve=9473
EOF

cat > "${MOCK_MODS}/grants/server/workflows.grant" <<'EOF'
version=1
principal_class=module
principal_ref=workflows
uid=self
executable=/usr/local/bin/aimee-wfe
serve=5000
EOF

stage_json="$(bash "${INSTALLER}" install \
  --smoothllm \
  --from-source "${MOCK_SRC}" \
  --build-dir "${MOCK_BUILD}" \
  --module-bundle "${MOCK_MODS}" \
  --memory-bundle "${MOCK_MEM}" \
  --stage-dir "${STAGE_OUT}" \
  --json)"

python3 - "$stage_json" <<'PY' && pass "stage --smoothllm JSON output" || fail "stage --smoothllm JSON output"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True and d["staged"] is True and d["prefix"] == "/usr"
PY

# Verify required files present (single aimee-embedded multicall binary + symlinks + full thin client SDK)
for req in \
  usr/bin/aimee-embedded \
  usr/bin/aimee \
  usr/bin/aimee-server \
  usr/bin/aimee-runtime-web \
  usr/bin/aimee-embedded-entrypoint \
  usr/bin/aimee-embedded-configure \
  usr/bin/aimee-embedded-install \
  usr/bin/aimee-server-entrypoint \
  usr/bin/aimee-memory-provision \
  usr/bin/aimee-memory-activate-account \
  usr/lib/libaimee-client.so \
  usr/include/aimee-client/cli_client.h \
  usr/lib/pkgconfig/aimee-client.pc \
  usr/lib/systemd/user/aimee-proxy.service \
  usr/share/aimee-embedded/aimee-native.service \
  usr/libexec/aimee-modules/aimee-module-config \
  usr/libexec/aimee-modules/aimee-module-postgres \
  usr/share/aimee-runtime-web/index.html \
  usr/lib/systemd/system/smoothllm-aimee-server.service \
  opt/aimee/module-grants/embedded.modules \
  opt/aimee/module-grants/embedded/config.grant \
  opt/aimee/memory/MANIFEST.json \
  opt/aimee/memory/bin/aims-db-module \
  opt/aimee/memory/provision/prepare.py \
  opt/aimee/memory/source/src/modules/process-contracts.json \
  opt/aimee/memory/source/tests/baselines/modules/canonical-inventory.yaml \
  etc/pam.d/aimee; do
  if [[ -e "${STAGE_OUT}/${req}" ]]; then
    pass "staged required file ${req}"
  else
    fail "missing staged file ${req}"
  fi
done

# Verify aimee and aimee-server are multicall symlinks to aimee-embedded (single executable)
if [[ -L "${STAGE_OUT}/usr/bin/aimee" && "$(readlink "${STAGE_OUT}/usr/bin/aimee")" == "aimee-embedded" && \
      -L "${STAGE_OUT}/usr/bin/aimee-server" && "$(readlink "${STAGE_OUT}/usr/bin/aimee-server")" == "aimee-embedded" ]]; then
  pass "aimee and aimee-server staged as multicall symlinks to aimee-embedded"
else
  fail "aimee and aimee-server should be symlinks to aimee-embedded"
fi

# Verify full-fat excluded modules/grants/ld.so.conf.d are ABSENT
for absent in \
  usr/libexec/aimee-modules/aimee-module-roundtable \
  usr/libexec/aimee-modules/aimee-module-kb-synthesis \
  opt/aimee/module-grants/embedded/roundtable.grant \
  opt/aimee/module-grants/embedded/workflows.grant \
  etc/ld.so.conf.d; do
  if [[ ! -e "${STAGE_OUT}/${absent}" ]]; then
    pass "excluded full-fat artifact absent: ${absent}"
  else
    fail "unexpected artifact staged: ${absent}"
  fi
done

# Verify grant path rewritten from /usr/local to /usr
if grep -q '^executable=/usr/libexec/aimee-modules/aimee-module-config$' "${STAGE_OUT}/opt/aimee/module-grants/embedded/config.grant"; then
  pass "rewrote embedded module grant executable path to /usr/libexec"
else
  fail "grant executable path not rewritten cleanly"
fi

# Verify systemd unit uses embedded profile defaults
unit_txt="$(cat "${STAGE_OUT}/usr/lib/systemd/system/smoothllm-aimee-server.service")"
if grep -q 'AIMEE_DEPLOYMENT_PROFILE=embedded' <<< "${unit_txt}" && \
   grep -q 'AIMEE_WEB_BASE_PATH=/aimee-app' <<< "${unit_txt}" && \
   grep -q 'ExecStart=/usr/bin/aimee-embedded-entrypoint' <<< "${unit_txt}" && \
   grep -q 'LimitSTACK=67108864' <<< "${unit_txt}"; then
  pass "rendered smoothllm-aimee-server.service contains embedded directives"
else
  fail "rendered smoothllm-aimee-server.service missing embedded directives"
fi

# Verify full thin-client proxy user unit and pkgconfig point to staged prefix
if grep -q '^ExecStart=/usr/bin/aimee proxy$' "${STAGE_OUT}/usr/lib/systemd/user/aimee-proxy.service" && \
   grep -q '^Libs: -L\${libdir} -laimee-client$' "${STAGE_OUT}/usr/lib/pkgconfig/aimee-client.pc"; then
  pass "full thin client proxy user unit and aimee-client.pc staged cleanly"
else
  fail "full thin client proxy unit or aimee-client.pc malformed"
fi

# Verify standalone staging with --aimee-native-bin stages aimee-native + aimee-native.service
MOCK_NATIVE_BIN="${TMP_DIR}/mock-aimee-native"
printf '#!/bin/sh\necho aimee-native 0.3.4\n' > "${MOCK_NATIVE_BIN}"
chmod 0755 "${MOCK_NATIVE_BIN}"
STAGE_STANDALONE="${TMP_DIR}/stage-standalone"
bash "${INSTALLER}" install \
  --from-source "${MOCK_SRC}" \
  --build-dir "${MOCK_BUILD}" \
  --module-bundle "${MOCK_MODS}" \
  --memory-bundle "${MOCK_MEM}" \
  --aimee-native-bin "${MOCK_NATIVE_BIN}" \
  --stage-dir "${STAGE_STANDALONE}" >/dev/null
if [[ -x "${STAGE_STANDALONE}/usr/local/bin/aimee-native" && \
      -f "${STAGE_STANDALONE}/etc/systemd/system/aimee-native.service" && \
      -f "${STAGE_STANDALONE}/usr/local/include/aimee-client/cli_client.h" && \
      -f "${STAGE_STANDALONE}/usr/local/lib/pkgconfig/aimee-client.pc" && \
      -f "${STAGE_STANDALONE}/usr/local/lib/systemd/user/aimee-proxy.service" ]]; then
  pass "standalone staging includes full thin client SDK, proxy unit, aimee-native, and aimee-native.service"
else
  fail "standalone staging missing thin client SDK or aimee-native artifacts"
fi

# Verify configure --dry-run --json contract
cfg_dry="$(bash "${INSTALLER}" configure --smoothllm --dry-run --json --llm-url http://127.0.0.1:8000/v1)"
python3 - "$cfg_dry" <<'PY' && pass "configure --dry-run --json contract" || fail "configure --dry-run --json contract"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True and d["action"] == "configure" and d["dry_run"] is True
assert d["auto_enroll"] is True and d["configure_native"] is True
assert d["aimee_native_root"] == "/var/lib/smoothllm/aimee-native"
assert d["llm_url"] == "http://127.0.0.1:8000/v1"
PY

# 4. Packager + --from-tarball roundtrip with SHA-256 check
TARBALL="${TMP_DIR}/aimee-embedded-linux-amd64.tar.gz"
bash "${PACKAGER}" --out "${TARBALL}" \
  --from-source "${MOCK_SRC}" \
  --build-dir "${MOCK_BUILD}" \
  --module-bundle "${MOCK_MODS}" >/dev/null
SHA="$(awk '{print $1}' "${TARBALL}.sha256")"
TAR_STAGE="${TMP_DIR}/stage-from-tarball"
bash "${INSTALLER}" install \
  --from-tarball "${TARBALL}" \
  --sha256 "${SHA}" \
  --stage-dir "${TAR_STAGE}" \
  --no-systemd >/dev/null
if [[ -x "${TAR_STAGE}/usr/local/bin/aimee-embedded" && \
      -L "${TAR_STAGE}/usr/local/bin/aimee" && \
      "$(readlink "${TAR_STAGE}/usr/local/bin/aimee")" == "aimee-embedded" && \
      -L "${TAR_STAGE}/usr/local/bin/aimee-server" && \
      -x "${TAR_STAGE}/usr/local/bin/aimee-runtime-web" ]]; then
  pass "tarball package + sha256 verified install roundtrip preserves aimee-embedded multicall symlinks"
else
  fail "tarball install roundtrip missing aimee-embedded multicall binaries/symlinks"
fi

# 5. Hookup zero-secret contract: stdin secret never echoed in dry-run or live mock CLI
SECRET_TOKEN="super-secret-one-time-token-98765"
hook_dry="$(printf '%s\n' "${SECRET_TOKEN}" | bash "${INSTALLER}" hookup \
  --smoothllm --non-interactive --dry-run --json \
  --mode remote --upstream-url https://aimee.lan:8743 --invitation-stdin)"
if grep -q "${SECRET_TOKEN}" <<< "${hook_dry}"; then
  fail "hookup --dry-run leaked stdin secret!"
else
  pass "hookup --dry-run --invitation-stdin keeps secret out of stdout"
fi

# Live hookup against mock thin CLI verifying --token-stdin (not argv) and 0700/0600 perms
MOCK_PREFIX="${TMP_DIR}/mock-prefix"
MOCK_PROFILE="${TMP_DIR}/mock-profile"
MOCK_ENV="${TMP_DIR}/mock-env/smoothllm-aimee-server"
mkdir -p "${MOCK_PREFIX}/bin" "$(dirname "${MOCK_ENV}")"
cat > "${MOCK_PREFIX}/bin/aimee" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
# Record argv to prove secret was NEVER passed on command line
printf '%s\n' "$*" >> "${AIMEE_HOME}/argv.log"
if [[ "$1" == "remote" && "$2" == "set" ]]; then
  if [[ "${4:-}" == "--token-stdin" ]]; then
    IFS= read -r tok
    [[ -n "$tok" ]] || exit 2
    mkdir -p "${AIMEE_HOME}/tls"
    printf '%s\n%s\n' "$3" "$tok" > "${AIMEE_HOME}/remote.conf"
    # Mirror real cli_remote.c: only mint a new cert if one is not already present
    if [[ ! -f "${AIMEE_HOME}/tls/client.crt" ]]; then
      printf 'CERT-FRESH' > "${AIMEE_HOME}/tls/client.crt"
      printf 'KEY-FRESH' > "${AIMEE_HOME}/tls/client.key"
    fi
    printf 'CA' > "${AIMEE_HOME}/remote-ca.pem"
    chmod 0644 "${AIMEE_HOME}/remote.conf" "${AIMEE_HOME}/tls/client.crt" "${AIMEE_HOME}/tls/client.key" "${AIMEE_HOME}/remote-ca.pem"
    exit 0
  fi
fi
if [[ "$1" == "remote" && "$2" == "enroll" ]]; then
  exit 0
fi
exit 0
EOF
chmod 0755 "${MOCK_PREFIX}/bin/aimee"

MOCK_NATIVE_ROOT="${TMP_DIR}/mock-native-root"
MOCK_NATIVE_ENV="${TMP_DIR}/mock-env/aimee-native"
cat > "${MOCK_PREFIX}/bin/aimee-native" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
if [[ "${1:-}" == "--version" ]]; then
  echo "aimee-native 0.3.4-test"
  exit 0
fi
root=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --root) root="$2"; shift 2 ;;
    connect-aimee) shift ;;
    --aimee-home) home="$2"; shift 2 ;;
    *) shift ;;
  esac
done
mkdir -p "${root}"
ep="$(head -n 1 "${home}/remote.conf")"
printf '{"schema":1,"endpoint":"%s","thinclient_home":"%s"}\n' "${ep}" "${home}" > "${root}/config.json"
chmod 0600 "${root}/config.json"
EOF
chmod 0755 "${MOCK_PREFIX}/bin/aimee-native"

# Seed existing host/SmoothLLM env keys to prove hookup preserves them verbatim
cat > "${MOCK_ENV}" <<'EOF'
AIMEE_DEPLOYMENT_PROFILE=embedded
AIMEE_HOME=/var/lib/aimee
AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=/etc/smoothllm/aimee-proxy.secret
AIMEE_WEB_TRUSTED_PROXY_USER_HEADER=X-Aimee-Forwarded-User
AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER=admin
AIMEE_MEMORY_PROVISION=on
AIMEE_MEMORY_TYPED_FACTS=off
SYNTHESIS_ENDPOINT=http://127.0.0.1:8000
SYNTHESIS_MODEL=nemochonk-nano-95b
AIMEE_MEMORY_ACCOUNTS=aimee,admin,smoothllm-aimee-native
AIMEE_EMBEDDED_AUTO_CONFIGURE=off
EOF
chmod 0640 "${MOCK_ENV}"

# Seed a stale/unbound cert in MOCK_PROFILE to prove hookup stashes it and mints a fresh bound cert
mkdir -p "${MOCK_PROFILE}/tls"
printf 'CERT-STALE' > "${MOCK_PROFILE}/tls/client.crt"
printf 'KEY-STALE' > "${MOCK_PROFILE}/tls/client.key"

hook_live="$(printf '%s\n' "${SECRET_TOKEN}" | bash "${INSTALLER}" hookup \
  --prefix "${MOCK_PREFIX}" \
  --env-file "${MOCK_ENV}" \
  --profile-dir "${MOCK_PROFILE}" \
  --aimee-native-root "${MOCK_NATIVE_ROOT}" \
  --native-env-file "${MOCK_NATIVE_ENV}" \
  --no-probe \
  --no-systemd \
  --non-interactive \
  --json \
  --mode remote \
  --upstream-url https://aimee.lan:8743 \
  --invitation-stdin)"

if grep -q "${SECRET_TOKEN}" <<< "${hook_live}" || \
   grep -q "${SECRET_TOKEN}" "${MOCK_PROFILE}/argv.log" || \
   grep -q "${SECRET_TOKEN}" "${MOCK_ENV}"; then
  fail "hookup leaked secret to stdout, argv, or env file!"
else
  pass "hookup passed secret exclusively via --token-stdin (zero leak in stdout/argv/env)"
fi

if grep -q '^remote enroll' "${MOCK_PROFILE}/argv.log"; then
  fail "hookup ran redundant 'remote enroll' after 'remote set' already enrolled mTLS cert!"
else
  pass "hookup preserved account-bound mTLS cert from 'remote set' (no redundant 'remote enroll')"
fi

if [[ "$(cat "${MOCK_PROFILE}/tls/client.crt")" == "CERT-FRESH" ]]; then
  pass "hookup stashed stale client cert before pairing new invitation token"
else
  fail "hookup reused stale client cert instead of minting fresh bound cert!"
fi

if grep -q '^AIMEE_UPSTREAM_URL=https://aimee.lan:8743$' "${MOCK_ENV}"; then
  pass "hookup persisted non-secret AIMEE_UPSTREAM_URL in env file"
else
  fail "hookup did not persist AIMEE_UPSTREAM_URL in env file"
fi

if grep -q '^AIMEE_MEMORY_ACCOUNTS=aimee,admin,smoothllm-aimee-native$' "${MOCK_ENV}" && \
   grep -q '^SYNTHESIS_ENDPOINT=http://127.0.0.1:8000$' "${MOCK_ENV}" && \
   grep -q '^SYNTHESIS_MODEL=nemochonk-nano-95b$' "${MOCK_ENV}" && \
   grep -q '^AIMEE_MEMORY_TYPED_FACTS=off$' "${MOCK_ENV}" && \
   grep -q '^AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE=/etc/smoothllm/aimee-proxy.secret$' "${MOCK_ENV}" && \
   grep -q '^AIMEE_EMBEDDED_AUTO_CONFIGURE=off$' "${MOCK_ENV}"; then
  pass "hookup preserved all pre-existing SmoothLLM/host env keys verbatim"
else
  fail "hookup clobbered pre-existing host env keys!"
fi

python3 - "$hook_live" <<'PY' && pass "hookup enforced 0700/0600 mTLS permissions, verified profile, and reported aimee_native" || fail "hookup mTLS/aimee_native verification failed"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["mtls_profile"]["enrolled"] is True
assert d["mtls_profile"]["secure"] is True, d["mtls_profile"]
assert isinstance(d.get("aimee_native"), dict), d
assert d["aimee_native"].get("connected") is True, d["aimee_native"]
PY

# Verify switching back to --mode local removes AIMEE_UPSTREAM_URL, clears stale remote creds, and preserves host keys
MOCK_ENV_LOCAL="${TMP_DIR}/mock-env/smoothllm-local-check"
MOCK_PROFILE_LOCAL="${TMP_DIR}/mock-profile-local"
cp "${MOCK_ENV}" "${MOCK_ENV_LOCAL}"
cp -a "${MOCK_PROFILE}" "${MOCK_PROFILE_LOCAL}"
bash "${INSTALLER}" hookup \
  --prefix "${MOCK_PREFIX}" \
  --env-file "${MOCK_ENV_LOCAL}" \
  --profile-dir "${MOCK_PROFILE_LOCAL}" \
  --aimee-native-root "${MOCK_NATIVE_ROOT}" \
  --native-env-file "${MOCK_NATIVE_ENV}" \
  --no-auto-enroll \
  --no-probe \
  --no-systemd \
  --non-interactive \
  --json \
  --mode local >/dev/null
if ! grep -q '^AIMEE_UPSTREAM_URL=' "${MOCK_ENV_LOCAL}" && \
   [[ ! -f "${MOCK_PROFILE_LOCAL}/remote.conf" ]] && \
   [[ ! -f "${MOCK_PROFILE_LOCAL}/tls/client.crt" ]] && \
   grep -q '^AIMEE_MEMORY_ACCOUNTS=aimee,admin,smoothllm-aimee-native$' "${MOCK_ENV_LOCAL}" && \
   grep -q '^AIMEE_MEMORY_TYPED_FACTS=off$' "${MOCK_ENV_LOCAL}"; then
  pass "hookup --mode local removed AIMEE_UPSTREAM_URL, cleared stale remote creds, and preserved host env keys"
else
  fail "hookup --mode local failed to clear stale creds or preserve env keys"
fi

# 6. Status --json check (verifies hookup auto-connected aimee-native + full thin_client reporting)
status_json="$(bash "${INSTALLER}" status \
  --prefix "${MOCK_PREFIX}" \
  --env-file "${MOCK_ENV}" \
  --profile-dir "${MOCK_PROFILE}" \
  --aimee-native-root "${MOCK_NATIVE_ROOT}" \
  --json)"
python3 - "$status_json" "${MOCK_PROFILE}" <<'PY' && pass "status --json reports embedded profile, thin_client, aimee_native, aims_memory, and mTLS state" || fail "status --json failed"
import json, sys
d = json.loads(sys.argv[1])
profile = sys.argv[2]
assert d["ok"] is True
assert d["profile"] == "embedded"
assert d["upstream_mode"] == "full_fat"
assert d["upstream_url"] == "https://aimee.lan:8743"
assert isinstance(d["aims_memory"], dict)
assert "bundle_installed" in d["aims_memory"] and "provisioned" in d["aims_memory"]
assert d["trusted_proxy_auth"] is False
assert d["mtls_profile"]["enrolled"] is True
assert d["mtls_profile"]["secure"] is True
assert d["thin_client"]["cli_installed"] is True
assert d["aimee_native"]["installed"] is True
assert d["aimee_native"]["connected"] is True
assert d["aimee_native"]["endpoint"] == "https://aimee.lan:8743"
assert d["aimee_native"]["thinclient_home"] == profile
PY

# 6b. Dry-run trusted proxy + aims-db options
plan_tp="$(bash "${INSTALLER}" install --smoothllm --plan-only --json \
  --trusted-proxy-secret-file /etc/smoothllm/aimee-proxy.secret \
  --trusted-proxy-user-header X-Aimee-Forwarded-User \
  --trusted-proxy-admin-user admin \
  --qdrant-url http://127.0.0.1:6333 \
  --embedder-url http://127.0.0.1:8081 \
  --synthesis-endpoint http://127.0.0.1:8421 \
  --synthesis-model qwen4-35b-a3b)"
python3 - "$plan_tp" <<'PY' && pass "dry-run trusted-proxy and aims-db flags validated" || fail "dry-run trusted-proxy flags failed"
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["memory_provision"] == "on"
assert d["trusted_proxy_secret_file"] == "/etc/smoothllm/aimee-proxy.secret"
PY

# 7. Reject shell metacharacters & non-https upstream
if bash "${INSTALLER}" hookup --dry-run --upstream-url "http://insecure:8743" >/dev/null 2>&1; then
  fail "should reject non-https upstream URL"
else
  pass "rejected non-https upstream URL"
fi

if bash "${INSTALLER}" hookup --dry-run --upstream-url 'https://aimee.lan:8743;id' >/dev/null 2>&1; then
  fail "should reject shell metacharacters in upstream URL"
else
  pass "rejected shell metacharacters in upstream URL"
fi

printf '\nSummary: %d passed, %d failed\n' "${PASS}" "${FAIL}"
[[ "${FAIL}" -eq 0 ]]
