#!/usr/bin/env python3
from pathlib import Path
import hashlib
import json
import sys

REQUIRED_FIELDS = {"id", "artifacts", "default", "boundary", "owner", "tests", "evidence", "limitations"}
VALID_AUTHORITIES = {"static", "unit", "integration", "packaged-process", "live-deployment"}


def digest_files(root: Path, paths: list[str]) -> str:
    h = hashlib.sha256()
    for rel in sorted(paths):
        p = root / rel
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(p.read_bytes())
        h.update(b"\0")
    return h.hexdigest()


def validate_claims(root: Path) -> tuple[int, list[str]]:
    registry = json.loads((root / "docs/security-claims.json").read_text())
    security = (root / "docs/SECURITY.md").read_text()
    seen: set[str] = set()
    errors: list[str] = []

    for claim in registry.get("claims", []):
        missing = REQUIRED_FIELDS - claim.keys()
        if missing:
            errors.append(f"{claim.get('id', '<unknown>')}: missing {sorted(missing)}")
            continue
        cid = claim["id"]
        if cid in seen or cid not in security:
            errors.append(f"{cid}: duplicate or absent from docs/SECURITY.md")
        seen.add(cid)
        for test in claim["tests"]:
            if not (root / test).is_file():
                errors.append(f"{cid}: missing evidence test {test}")
        authority = claim.get("authority")
        if authority is not None and authority not in VALID_AUTHORITIES:
            errors.append(
                f"{cid}: invalid proof authority {authority!r} (allowed: {sorted(VALID_AUTHORITIES)})"
            )
        owner_files = claim.get("owner_files")
        owner_sha256 = claim.get("owner_sha256")
        if owner_sha256 is not None and owner_files is None:
            errors.append(f"{cid}: owner_sha256 requires owner_files")
        if owner_files is not None:
            if not isinstance(owner_files, list) or not owner_files:
                errors.append(f"{cid}: owner_files must be a non-empty list of paths")
            else:
                missing_owners = [f for f in owner_files if not (root / f).is_file()]
                if missing_owners:
                    errors.append(f"{cid}: missing owner_files {missing_owners}")
                elif owner_sha256 is not None:
                    actual = digest_files(root, owner_files)
                    if actual != owner_sha256:
                        errors.append(
                            f"{cid}: stale owner_sha256 (recorded {owner_sha256[:12]}, actual {actual[:12]}); "
                            "re-verify claim evidence after owner changes"
                        )
    return len(seen), errors


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    count, errors = validate_claims(root)
    if errors:
        print("security-claims-check: failed\n" + "\n".join(errors), file=sys.stderr)
        return 1
    print(f"security-claims-check: {count} release-qualified claims")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
