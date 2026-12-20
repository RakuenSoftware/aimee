#!/usr/bin/env bash
# package-embedded-tarball.sh — Assemble a standalone Linux aimee-embedded tarball
# from either a built OCI image (--from-image) or a local source build (--from-source)
# using install-embedded.sh --stage-dir as the single source of truth.
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_FILE=""
ARCH="$(uname -m)"
case "${ARCH}" in
  x86_64)  ARCH="amd64" ;;
  aarch64) ARCH="arm64" ;;
esac
PREFIX="/usr/local"
EXTRA_ARGS=()

usage() {
  cat <<'EOF'
Usage: package-embedded-tarball.sh --out <path.tar.gz> [install-embedded.sh source options]

Examples:
  scripts/package-embedded-tarball.sh --out dist/aimee-embedded-linux-amd64.tar.gz \
      --from-image ghcr.io/rakuensoftware/aimee:testing
  scripts/package-embedded-tarball.sh --out dist/aimee-embedded-linux-amd64.tar.gz \
      --from-source . --build-dir build --module-bundle build/module-runtime
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out)
      OUT_FILE="${2:?--out requires a destination .tar.gz path}"
      shift 2
      ;;
    --arch)
      ARCH="${2:?--arch requires an architecture name}"
      shift 2
      ;;
    --prefix)
      PREFIX="${2:?--prefix requires a prefix}"
      EXTRA_ARGS+=("$1" "$2")
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      EXTRA_ARGS+=("$1")
      shift
      ;;
  esac
done

if [[ -z "${OUT_FILE}" ]]; then
  OUT_FILE="${REPO_DIR}/dist/aimee-embedded-linux-${ARCH}.tar.gz"
fi

STAGE_TMP="$(mktemp -d)"
trap 'rm -rf "${STAGE_TMP}"' EXIT

mkdir -p "$(dirname "${OUT_FILE}")"
bash "${REPO_DIR}/install-embedded.sh" install \
  --stage-dir "${STAGE_TMP}" \
  --no-systemd \
  --no-ldconfig \
  "${EXTRA_ARGS[@]}"

tar -C "${STAGE_TMP}" --sort=name --owner=0 --group=0 --numeric-owner -czf "${OUT_FILE}" .
sha256sum "${OUT_FILE}" > "${OUT_FILE}.sha256"
printf 'Built embedded tarball: %s\n' "${OUT_FILE}"
cat "${OUT_FILE}.sha256"
