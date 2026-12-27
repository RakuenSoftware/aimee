#!/usr/bin/env python3
"""Provision the memory installation of one Aimee instance. Idempotent.

Runs as root in the one-shot `aimee-memory-init` service, before the
application container exists. The image carries the memory bundle (executables
and provisioning scripts) under /opt/aimee/memory; this command turns it into an
installation that belongs to this deployment:

  fresh    no installation yet: generate the instance's memory identity, grants
           and owner key, prepare /opt/aims-memory/<role>, verify it, and create
           the writable subtree <home>/private-memory/<role>.
  current  the installation matches this image: verify and change nothing.
  update   the installation was prepared by a different image, or the
           requested accounts or embedding provider changed: prepare again
           under the same memory identity while keeping the owner key and the
           stored memory, then switch the configuration over. Refused while the
           application is running, except that a changed account list, shared
           scope or embedder keeps the current installation until the next start.

A KB serves the shared scopes in AIMEE_MEMORY_SHARED_SCOPES: `global` always, and
by default every project and workspace (`project:*`, `workspace:*`); listing
`project:NAME` / `workspace:NAME` instead limits it to those.

The embedding provider is pinned by identity. The startup helpers read it from
the embedder image and pass it on standard input; without input the recorded
provider is kept, and a first provisioning without one has no vector retrieval.

Nothing here starts a service. The application mounts /opt/aims-memory
read-only and only the three directories of the home subtree read-write.
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

BUNDLE = Path(os.environ.get('AIMEE_MEMORY_BUNDLE', '/opt/aimee/memory'))
ROOT = Path('/opt/aims-memory')
HOME = Path(os.environ.get('AIMEE_HOME', '/var/lib/aimee'))
RUNTIME_USER = 'aimee'
NAMESPACE_PREFIX = 'aimee'
DB_REF, OUTBOUND_REF, SCHEMA_ADMIN_REF = 180, 181, 182
MUTABLE = ('etc', 'state', 'run')
BUNDLE_COPIES = {'libexec/aims-db-module': 'aims-db-module', 'libexec/aimee-memory-module': 'aimee-memory-module',
                 'libexec/memory-profile': 'memory-profile',
                 'libexec/aims-overlay-schema-bootstrap': 'aims-overlay-schema-bootstrap'}


class Refused(Exception):
    """A condition the operator has to resolve; the message says how."""


def log(message: str) -> None:
    print(f'[memory-provision] {message}', flush=True)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for block in iter(lambda: handle.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def accounts(role: str, value: str | None) -> list[str]:
    """The accounts whose memory this installation serves.

    A Server serves each named account's personal memory; a KB has one shared
    owner account. Grants name accounts exactly, so the list is re-evaluated at
    every start and an added or removed account re-prepares the installation.
    """
    names = [name.strip() for name in (value or RUNTIME_USER).split(',') if name.strip()]
    if role == 'kb':
        return [RUNTIME_USER]
    if RUNTIME_USER not in names:
        names.insert(0, RUNTIME_USER)
    if len(names) > 32 or len(set(names)) != len(names):
        raise Refused('AIMEE_MEMORY_ACCOUNTS must name at most 32 distinct accounts')
    for name in names:
        if len(name) > 128 or any(ord(char) < 33 or ord(char) > 126 for char in name):
            raise Refused(f'AIMEE_MEMORY_ACCOUNTS has an invalid account name: {name!r}')
    return names


def resource_binary(role: str) -> Path:
    """Resolve the installed aimee-server or aimee-kb ELF binary across /usr/local and /usr prefixes."""
    override = (os.environ.get('AIMEE_RESOURCE_BINARY') or '').strip()
    if override:
        return Path(override)
    for candidate in (Path(f'/usr/local/bin/aimee-{role}'), Path(f'/usr/bin/aimee-{role}')):
        if candidate.is_file():
            return candidate
    found = shutil.which(f'aimee-{role}')
    if found:
        return Path(found)
    return Path(f'/usr/local/bin/aimee-{role}')


def module_manifest_path(role: str) -> Path:
    override = (os.environ.get('AIMEE_MODULE_MANIFEST') or '').strip()
    if override and Path(override).is_file():
        return Path(override)
    return Path(f'/opt/aimee/module-grants/{role}.modules')


def module_grant_dir(role: str) -> Path:
    override = (os.environ.get('AIMEE_MODULE_GRANT_SRC') or '').strip()
    if override and Path(override).is_dir():
        return Path(override)
    return Path(f'/opt/aimee/module-grants/{role}')


def browser_logins(home: Path) -> list[str]:
    """Browser accounts that can sign in, from the record runtime-web keeps in the home volume.

    Each line is `<user>:<shadow verifier>`; a locked or empty verifier is not a
    usable login. Only names are read. The first-boot login is included while
    it has not been replaced. Previously activated PAM/trusted-proxy accounts in
    pam-accounts.json are also preserved across re-prepares.
    """
    names = []
    record = home / 'webchat' / 'identities'
    if record.is_file():
        for line in record.read_text(errors='replace').splitlines():
            name, _, verifier = line.partition(':')
            if name and verifier and verifier[0] not in '!*':
                names.append(name)
    bootstrap, replaced = home / 'webchat' / 'bootstrap-user', home / 'webchat' / 'bootstrap-replaced'
    if bootstrap.is_file() and not replaced.exists():
        # One line, `<origin>:<name>` (origin `generated` or `explicit`).
        names.append(bootstrap.read_text(errors='replace').strip().partition(':')[2])
    roster = home / 'private-memory' / 'pam-accounts.json'
    if roster.is_file():
        try:
            data = json.loads(roster.read_text(errors='replace'))
            if isinstance(data, dict) and isinstance(data.get('accounts'), list):
                names.extend(n for n in data['accounts'] if isinstance(n, str))
        except (OSError, ValueError):
            pass
    valid = [name for name in names if name and len(name) <= 128 and all(32 < ord(char) < 127 for char in name)]
    return sorted(set(valid))


def served_accounts(role: str, value: str | None, home: Path) -> str:
    """The configured account list plus every browser login, as one list for `accounts`."""
    names = [name.strip() for name in (value or RUNTIME_USER).split(',') if name.strip()]
    if role == 'server':
        for name in browser_logins(home):
            if name not in names:
                names.append(name)
        if RUNTIME_USER not in names:
            names.insert(0, RUNTIME_USER)
        if len(names) > 32:
            log(f'{len(names)} accounts would be served but memory serves at most 32; '
                f'not served: {", ".join(names[32:])}. Name the ones to serve first in AIMEE_MEMORY_ACCOUNTS')
            names = names[:32]
    return ','.join(names)


OPEN_SHARED_SCOPES = 'global,project:*,workspace:*'


def shared_scopes(role: str, value: str | None) -> list[str]:
    """The shared scopes a KB serves.

    `global` is always served. `project:*` and `workspace:*` serve every project
    or workspace a caller names (the default); `project:NAME` and
    `workspace:NAME` serve one each, for a KB limited to a fixed list.
    """
    if role != 'kb':
        return []
    names = [name.strip() for name in (value or OPEN_SHARED_SCOPES).split(',') if name.strip()]
    if 'global' not in names:
        names.insert(0, 'global')
    if len(names) > 96 or len(set(names)) != len(names):
        raise Refused('AIMEE_MEMORY_SHARED_SCOPES must name at most 96 distinct scopes')
    for name in names:
        kind, _, scope = name.partition(':')
        if name in ('project:*', 'workspace:*'):
            continue
        if name != 'global' and (kind not in ('project', 'workspace') or not scope or len(scope) > 128
                                 or scope.startswith('_') or any(ord(char) < 33 or ord(char) > 126 for char in scope)):
            raise Refused(f'AIMEE_MEMORY_SHARED_SCOPES has an invalid scope: {name!r} '
                          '(use global, project:*, workspace:*, project:NAME or workspace:NAME)')
    return names


def stale_reasons(prefix: Path, role: str, bundle: Path = BUNDLE) -> list[str]:
    """Why a prepared installation does not belong to this image; empty when it does."""
    manifest = json.loads((prefix / 'overlay-manifest.json').read_text())
    files = manifest.get('files', {})
    reasons = []
    if manifest.get('container_provisioner_sha256') != sha256(bundle / 'provision/prepare.py'):
        reasons.append('memory launcher provisioner differs')
    for relative, name in BUNDLE_COPIES.items():
        if files.get(relative) != sha256(bundle / 'bin' / name):
            reasons.append(f'memory executable {name} differs')
    resource = resource_binary(role)
    if not resource.is_file() or files.get(f'bin/aimee-{role}') != sha256(resource):
        reasons.append(f'aimee-{role} differs')
    for original, pin in (manifest.get('container_public_executables') or {}).items():
        path = Path(original)
        if not path.is_file() or sha256(path) != pin.get('sha256'):
            reasons.append(f'{original} differs')
    return reasons


def application_running(role: str, home: Path = HOME) -> bool:
    """True when something accepts connections on this role's module bus socket."""
    path = home / f'{role}-module-bus.sock'
    if not path.exists():
        return False
    for kind in (socket.SOCK_STREAM, socket.SOCK_SEQPACKET):
        probe = socket.socket(socket.AF_UNIX, kind)
        probe.settimeout(2)
        try:
            probe.connect(str(path))
            return True
        except OSError:
            continue
        finally:
            probe.close()
    return False


def as_runtime_user(*argv: str) -> None:
    command = ['runuser', '-u', RUNTIME_USER, '--', 'env', 'PYTHONDONTWRITEBYTECODE=1', 'python3', *argv]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    for line in result.stdout.splitlines():
        log(line)
    if result.returncode:
        raise Refused(f'{Path(argv[0]).name} failed with exit {result.returncode}')


def owned(path: Path) -> None:
    shutil.chown(path, RUNTIME_USER, RUNTIME_USER)


def prepare(role: str, prefix: Path, inputs: Path, adopt: Path | None) -> None:
    provision, binaries = BUNDLE / 'provision', BUNDLE / 'bin'
    scope = 'personal' if role == 'server' else 'shared'
    argv = [str(provision / 'prepare.py'), '--container-install', '--aimee-source', str(BUNDLE / 'source'),
            '--role', role, '--prefix', str(prefix),
            '--module-manifest', str(module_manifest_path(role)),
            '--grant-dir', str(module_grant_dir(role)),
            # Plugin grants an operator installs in the instance's own module
            # directory join the installation's policy at each start.
            '--operator-grants', str(HOME / 'modules.d' / role),
            '--db-config', str(inputs / 'database.json'), '--frontend-config', str(inputs / 'frontend.json'),
            '--resource-binary', str(resource_binary(role)),
            '--db-binary', str(binaries / 'aims-db-module'), '--memory-binary', str(binaries / 'aimee-memory-module'),
            '--profile-binary', str(binaries / 'memory-profile'),
            '--bootstrap-binary', str(binaries / 'aims-overlay-schema-bootstrap'),
            '--owner-bootstrap-binary', str(binaries / 'aims-db-owner-bootstrap'),
            '--db-ref', str(DB_REF), '--outbound-ref', str(OUTBOUND_REF),
            '--schema-admin', f'{NAMESPACE_PREFIX}-{scope}={SCHEMA_ADMIN_REF}']
    if adopt is not None:
        argv += ['--adopt-source-owner', str(adopt)]
    if (inputs / 'processing-plan.json').is_file():
        # Typed facts: the memory module's processing operator calls the
        # synthesis model on the KB's global scope or the Server account's
        # personal memory; aims-db stores the facts.
        argv += ['--processing-plan', str(inputs / 'processing-plan.json'),
                 '--processing-worker-binary', str(binaries / 'memory-processing-operator'),
                 '--typed-facts-synthesis', str(inputs / 'typed-facts-synthesis.json')]
    as_runtime_user(*argv)
    as_runtime_user(str(provision / 'verify.py'), str(prefix))


def owned_tree(path: Path) -> None:
    """Recursively assign RUNTIME_USER ownership to a private state subtree."""
    if os.geteuid() != 0 or not path.exists() or path.is_symlink():
        return
    owned(path)
    for child in path.rglob('*'):
        if not child.is_symlink():
            owned(child)


def seal_embedded_prefix(prefix: Path) -> None:
    """Seal immutable prefix artifacts root-owned for host (non-RO-mount) embedded installs.

    In Docker containers `/opt/aims-memory` is bind-mounted read-only into the
    application container. On a Linux host (`AIMEE_DEPLOYMENT_PROFILE=embedded`)
    there is no separate read-only mount, so `aims-overlay-schema-bootstrap`
    requires `image_manifest_trusted`: root-owned non-writable ancestor dirs
    (`0755`), `overlay-manifest.json` (`0444`), `aims-overlay-schema-bootstrap`
    (`0555`), and the `image_packaging` lineage record. Mutable `etc`/`state`/
    `run` subtrees remain owned by `RUNTIME_USER`.
    """
    manifest_path = prefix / 'overlay-manifest.json'
    bootstrap_bin = prefix / 'libexec' / 'aims-overlay-schema-bootstrap'
    if not manifest_path.is_file() or not bootstrap_bin.is_file():
        return
    is_root = os.geteuid() == 0
    raw_before = manifest_path.read_bytes()
    manifest = json.loads(raw_before)
    if not isinstance(manifest.get('image_packaging'), dict):
        orig_sha = hashlib.sha256(raw_before).hexdigest()
        manifest.setdefault('modes', {})['libexec/aims-overlay-schema-bootstrap'] = 0o555
        manifest['image_packaging'] = {
            'schema_version': 1,
            'original_manifest_sha256': orig_sha,
            'immutable_owner_uid': 0,
            'immutable_directories_mode': 0o755,
            'immutable_executable_mode': 0o555,
            'immutable_text_mode': 0o444,
            'mutable_configuration_and_data_unchanged': True,
        }
        tmp_manifest = prefix / 'overlay-manifest.json.seal'
        tmp_manifest.write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n', encoding='utf-8')
        if is_root:
            os.chown(tmp_manifest, 0, 0)
        os.chmod(tmp_manifest, 0o444)
        tmp_manifest.replace(manifest_path)
    else:
        if is_root:
            os.chown(manifest_path, 0, 0)
        os.chmod(manifest_path, 0o444)

    for directory in (ROOT, prefix, prefix / 'libexec', prefix / 'bin', prefix / 'grants'):
        if directory.is_dir() and not directory.is_symlink():
            if is_root:
                os.chown(directory, 0, 0)
            os.chmod(directory, 0o755)
    if is_root:
        os.chown(bootstrap_bin, 0, 0)
    os.chmod(bootstrap_bin, 0o555)


def install_home(prefix: Path) -> None:
    """Create or confirm the writable subtree; the prepared installer verifies every pin."""
    if os.environ.get('AIMEE_DEPLOYMENT_PROFILE') == 'embedded':
        seal_embedded_prefix(prefix)
    result = subprocess.run(['python3', str(prefix / 'libexec/compose_install_home.py'), '--prefix', str(prefix)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    for line in result.stdout.splitlines():
        log(line)
    if result.returncode:
        raise Refused('the writable memory subtree could not be initialized or does not match the installation')
    # Ensure host installs (where `aimee` may not have UID 1000) keep runtime ownership.
    role = prefix.name
    owned_tree(HOME / 'private-memory' / role)


def _dir_has_files(path: Path | None) -> bool:
    """True when `path` is a real directory holding at least one non-symlink file."""
    if path is None or not path.is_dir() or path.is_symlink():
        return False
    return any(entry.is_file() and not entry.is_symlink() for entry in path.rglob('*'))


def _state_subdirs(prefix: Path) -> tuple[str, ...]:
    """Return persistent state subpaths (e.g. 'state', 'shared-owner/state') declared by the manifest."""
    manifest_path = prefix / 'overlay-manifest.json'
    if manifest_path.is_file() and not manifest_path.is_symlink():
        try:
            manifest = json.loads(manifest_path.read_text())
            mutable = (manifest.get('container_install') or {}).get('mutable_directories')
            if isinstance(mutable, list):
                states = tuple(
                    entry for entry in mutable
                    if isinstance(entry, str) and (entry == 'state' or entry.endswith('/state'))
                )
                if states:
                    return states
        except (OSError, ValueError):
            pass
    return ('state',)


def _any_state_has_files(base: Path) -> bool:
    if not base.is_dir() or base.is_symlink():
        return False
    return any(_dir_has_files(base / rel) for rel in _state_subdirs(base))


def _reject_symlinks(path: Path | None) -> None:
    if path is None or not (path.exists() or path.is_symlink()):
        return
    if path.is_symlink():
        raise Refused(f'private memory state path cannot be a symlink: {path}')
    if path.is_dir() and any(entry.is_symlink() for entry in path.rglob('*')):
        raise Refused(f'private memory state directory cannot contain symlinks: {path}')


def _copy_state_tree_atomic(src: Path, dst: Path) -> None:
    """Atomically replace `dst` with a symlink-free copy of `src`, preserving empty skeleton subdirs."""
    if not src.is_dir() or src.is_symlink():
        raise Refused(f'private memory state source must be a regular directory: {src}')
    _reject_symlinks(src)
    _reject_symlinks(dst)
    dst.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    staged = dst.parent / f'.{dst.name}.sync-new'
    backup = dst.parent / f'.{dst.name}.sync-old'
    for stale in (staged, backup):
        if stale.is_symlink():
            stale.unlink()
        elif stale.exists():
            shutil.rmtree(stale)
    shutil.copytree(src, staged, symlinks=False)
    if dst.is_dir():
        for sub in sorted(dst.rglob('*')):
            if sub.is_dir() and not sub.is_symlink():
                rel = sub.relative_to(dst)
                target = staged / rel
                if not target.exists():
                    target.mkdir(mode=0o700, parents=True, exist_ok=True)
    staged.chmod(0o700)
    owned_tree(staged)
    had_dst = dst.exists()
    if had_dst:
        dst.rename(backup)
    try:
        staged.rename(dst)
    except BaseException:
        if had_dst and backup.exists() and not dst.exists():
            backup.rename(dst)
        if staged.exists():
            shutil.rmtree(staged, ignore_errors=True)
        raise
    if backup.exists():
        shutil.rmtree(backup)


def sync_embedded_host_state(prefix: Path, installed: Path, retired: Path | None = None) -> list[str]:
    """Keep host `/opt/aims-memory/<role>/state` and `<home>/private-memory/<role>/state` aligned.

    In Docker containers, Compose bind-mounts `<home>/private-memory/<role>/state`
    onto `/opt/aims-memory/<role>/state`, so `prepare.py --adopt-source-owner`
    deliberately leaves `prefix/state/native-db` as an empty placeholder.

    On bare-metal embedded Linux hosts (`AIMEE_DEPLOYMENT_PROFILE=embedded`) there
    is no bind mount: `aims-db` runs directly against `prefix/state`. Without this
    host-state sync, an upgrade replaces `prefix` with an empty placeholder while
    adopting the existing `source-owner.key`, causing `aims-db` to create a fresh
    database with a mismatched owner UUID and discarding prior live state.
    """
    actions: list[str] = []
    for rel in _state_subdirs(prefix):
        p_state = prefix / rel
        i_state = installed / rel
        r_state = (retired / rel) if retired is not None else None
        _reject_symlinks(p_state)
        _reject_symlinks(i_state)
        _reject_symlinks(r_state)
        if retired is not None:
            if _dir_has_files(r_state):
                _copy_state_tree_atomic(r_state, p_state)
                _copy_state_tree_atomic(p_state, i_state)
                log(f'restored embedded host {rel} from retired installation into {p_state} and synced {i_state}')
                actions.append(f'restored-retired:{rel}')
            elif _dir_has_files(i_state):
                _copy_state_tree_atomic(i_state, p_state)
                log(f'restored embedded host {rel} from {i_state} into {p_state}')
                actions.append(f'restored-installed:{rel}')
        else:
            if not _dir_has_files(p_state) and _dir_has_files(i_state):
                _copy_state_tree_atomic(i_state, p_state)
                log(f'restored missing embedded host {rel} from {i_state} into {p_state}')
                actions.append(f'healed-prefix:{rel}')
            elif _dir_has_files(p_state):
                _copy_state_tree_atomic(p_state, i_state)
                actions.append(f'synced-installed:{rel}')
    return actions


def supplied_identity(raw: bytes) -> dict | None:
    """The embedder health document handed over on standard input, if any."""
    if not raw.strip():
        return None
    try:
        health = json.loads(raw)
    except ValueError as error:
        raise Refused('standard input is not an embedder identity document') from error
    if not isinstance(health, dict) or not isinstance(health.get('embedding_identity'), dict) \
            or not isinstance(health.get('embedding_identity_digest'), str):
        raise Refused('standard input is not an embedder identity document')
    return health


def recorded_policy(inputs: Path) -> dict | None:
    """What the saved inputs were generated for, or None before first provisioning."""
    report = inputs / 'OPERATOR_POLICY_SAFE.json'
    if not report.is_file():
        if inputs.exists():
            raise Refused(f'{inputs} is incomplete; restore the home volume from backup')
        return None
    policy = json.loads(report.read_text())
    policy['typed_facts'] = recorded_typed_facts(inputs)
    policy['retrieval_health'] = recorded_retrieval_health(inputs)
    return policy


def pam_registry_policy() -> dict:
    return dict(path=str(HOME / 'private-memory' / 'pam-accounts.json'),
                user_template='aimee', maintenance_template='native-maintenance:aimee')


def pam_registry_changed(role: str, inputs: Path) -> bool:
    if role != 'server':
        return False
    configuration = json.loads((inputs / 'database.json').read_text())
    return configuration.get('pam_account_registry') != pam_registry_policy()


def desired_policy(role: str, recorded: dict | None, requested_accounts: str | None, health: dict | None,
                   requested_scopes: str | None = None) -> dict:
    """Accounts, shared scopes and embedding provider this run asks for; unspecified parts keep the recorded value."""
    if requested_accounts is None and recorded is not None:
        names = list(recorded['accounts'])
    else:
        names = accounts(role, requested_accounts)
    if requested_scopes is None and recorded is not None:
        scopes = list(recorded.get('shared_scopes', []))
    else:
        scopes = shared_scopes(role, requested_scopes)
    if health is not None:
        digest = health['embedding_identity_digest']
    else:
        digest = recorded.get('embedding_provider_identity_digest') if recorded else None
    return {'accounts': names, 'shared_scopes': scopes,
            'embedding_provider_identity_digest': digest, 'typed_facts': typed_facts(role),
            'retrieval_health': retrieval_health(role)}


def retrieval_health(role: str) -> dict | None:
    """The optional retrieval health collector, as in 1.0: off unless the operator
    sets AIMEE_MEMORY_HEALTH_ENABLED=1 on a Server. AIMEE_MEMORY_HEALTH_SAMPLE_PPM
    (1-1000000) samples whole invocations; unset means every invocation."""
    if role != 'server' or os.environ.get('AIMEE_MEMORY_HEALTH_ENABLED', '') != '1':
        return None
    selection = {'enabled': True}
    raw = os.environ.get('AIMEE_MEMORY_HEALTH_SAMPLE_PPM', '')
    if raw:
        if not raw.isdigit() or not 1 <= int(raw) <= 1000000:
            raise Refused('AIMEE_MEMORY_HEALTH_SAMPLE_PPM must be a whole number from 1 to 1000000')
        selection['sample_ppm'] = int(raw)
    return selection


def recorded_retrieval_health(inputs: Path) -> dict | None:
    path = inputs / 'RETRIEVAL_HEALTH.json'
    return json.loads(path.read_text()) if path.is_file() else None


# The client identity a managed KB issues itself for the aimee-llm sidecar.
MANAGED_SYNTHESIS_IDENTITY = {'ca_file': '/run/aimee-model-tls/synthesis/client/ca.pem',
                              'cert_file': '/run/aimee-model-tls/synthesis/client/client.pem',
                              'key_file': '/run/aimee-model-tls/synthesis/client/client.key'}


def typed_facts(role: str) -> dict | None:
    """The synthesis model an instance derives typed facts with, or None.

    The same settings the KB's synthesis client uses: SYNTHESIS_ENDPOINT and
    SYNTHESIS_MODEL, and for an https endpoint the client identity in
    SYNTHESIS_CA_FILE / SYNTHESIS_CERT_FILE / SYNTHESIS_KEY_FILE. With managed model
    services the KB's client always presents the identity it issued for the
    aimee-llm sidecar (agent_bridge.c), so that is the default here too. A Server
    processes its account's personal memory and a KB its shared memory;
    AIMEE_MEMORY_TYPED_FACTS=off keeps either plain."""
    if os.environ.get('AIMEE_MEMORY_TYPED_FACTS', 'on') == 'off':
        return None
    endpoint = (os.environ.get('SYNTHESIS_ENDPOINT') or '').rstrip('/')
    model = os.environ.get('SYNTHESIS_MODEL') or ''
    if not endpoint or not model:
        return None
    upstream = endpoint if endpoint.endswith('/v1') else endpoint + '/v1'
    selection = {'model': model, 'upstream': upstream}
    if upstream.startswith('https://'):
        files = {key: os.environ.get(env) or '' for key, env in
                 (('ca_file', 'SYNTHESIS_CA_FILE'), ('cert_file', 'SYNTHESIS_CERT_FILE'),
                  ('key_file', 'SYNTHESIS_KEY_FILE'))}
        if os.environ.get('AIMEE_MODEL_SERVICES_ENABLED') == '1':
            files = dict(MANAGED_SYNTHESIS_IDENTITY)
        if not all(files.values()):
            log('typed facts stay off: the https synthesis endpoint has no client identity '
                '(SYNTHESIS_CA_FILE, SYNTHESIS_CERT_FILE, SYNTHESIS_KEY_FILE)')
            return None
        selection.update(files)
    elif not upstream.startswith('http://127.0.0.1:'):
        log('typed facts stay off: a plain http synthesis endpoint must be loopback')
        return None
    return selection


def recorded_typed_facts(inputs: Path) -> dict | None:
    path = inputs / 'TYPED_FACTS.json'
    return json.loads(path.read_text()) if path.is_file() else None


def policy_changes(recorded: dict, desired: dict) -> list[str]:
    changes = []
    if list(recorded['accounts']) != desired['accounts']:
        changes.append('accounts')
    if list(recorded.get('shared_scopes', [])) != desired['shared_scopes']:
        changes.append('shared scopes')
    if recorded.get('embedding_provider_identity_digest') != desired['embedding_provider_identity_digest']:
        changes.append('embedding provider')
    if recorded.get('typed_facts') != desired.get('typed_facts'):
        changes.append('typed facts')
    if recorded.get('retrieval_health') != desired.get('retrieval_health'):
        changes.append('retrieval health')
    return changes


def preserve_qdrant_namespace(inputs: Path, previous: Path | None) -> bool:
    """Keep the instance's Qdrant namespace across policy regenerations (like node)."""
    if previous is None:
        return False
    prev_db, new_db = previous / 'database.json', inputs / 'database.json'
    if not prev_db.is_file() or not new_db.is_file():
        return False
    prev_ns = (json.loads(prev_db.read_text()).get('qdrant') or {}).get('namespace')
    if not isinstance(prev_ns, str) or not prev_ns:
        return False
    configured = json.loads(new_db.read_text())
    if not isinstance(configured.get('qdrant'), dict) or configured['qdrant'].get('namespace') == prev_ns:
        return False
    configured['qdrant']['namespace'] = prev_ns
    new_db.write_text(json.dumps(configured, indent=2) + '\n')
    new_db.chmod(0o600)
    owned(new_db)
    return True


def saved_embedding_health(previous: Path | None, expected_digest: str) -> dict | None:
    """Reconstruct the verified embedding health document from previous inputs when the embedder did not change."""
    if previous is None:
        return None
    prev_db, prev_policy = previous / 'database.json', previous / 'OPERATOR_POLICY_SAFE.json'
    if not prev_db.is_file() or not prev_policy.is_file():
        return None
    try:
        recorded_digest = json.loads(prev_policy.read_text()).get('embedding_provider_identity_digest')
        identity = (json.loads(prev_db.read_text()).get('embeddings') or {}).get('expected_identity')
    except (OSError, ValueError, TypeError):
        return None
    if recorded_digest != expected_digest or not isinstance(identity, dict):
        return None
    dims = identity.get('dimensions')
    if type(dims) is not int or dims <= 0:
        return None
    return {
        'status': 'ok',
        'dim': dims,
        'embedding_identity': identity,
        'embedding_identity_digest': expected_digest,
    }


def write_inputs(role: str, inputs: Path, desired: dict, health: dict | None, node: str | None, previous: Path | None = None) -> None:
    """Generate operator inputs into a directory that must not exist yet."""
    argv = [str(BUNDLE / 'provision/operator_inputs.py'), '--role', role, '--namespace-prefix', NAMESPACE_PREFIX,
            '--output', str(inputs)]
    for name in desired['accounts']:
        argv += ['--account', name]
    for scope in desired['shared_scopes']:
        argv += ['--shared-scope', scope]
    if node is not None:
        argv += ['--node', node]
    handed = None
    if desired['embedding_provider_identity_digest'] is not None:
        effective_health = health
        if effective_health is None:
            effective_health = saved_embedding_health(previous, desired['embedding_provider_identity_digest'])
        if effective_health is None:
            raise Refused('the embedding provider identity is needed to regenerate the memory configuration; '
                          'start through scripts/compose-local.sh so it can be read from the embedder image')
        handed = inputs.parent / f'.embedding-health-{role}.json'
        handed.write_text(json.dumps(effective_health))
        handed.chmod(0o600)
        owned(handed)
        argv += ['--embedding-health', str(handed)]
    try:
        as_runtime_user(*argv)
    finally:
        if handed is not None:
            handed.unlink(missing_ok=True)
    if role == 'server':
        database = inputs / 'database.json'
        configured = json.loads(database.read_text())
        configured['pam_account_registry'] = pam_registry_policy()
        database.write_text(json.dumps(configured, indent=2) + '\n')
        database.chmod(0o600)
        owned(database)
    preserve_qdrant_namespace(inputs, previous)
    selection = desired.get('typed_facts')
    if selection is not None:
        argv = [str(BUNDLE / 'provision/processing_kb_inputs.py'), '--inputs', str(inputs),
                '--profile-binary', str(BUNDLE / 'bin/memory-profile'), '--model', selection['model'],
                '--upstream', selection['upstream'],
                # The instance's ontology authority and graph outlive any one
                # generation of inputs.
                '--ontology-key', str(inputs.parent / f'typed-facts-{role}.key'),
                '--graph-file', str(inputs.parent / f'typed-facts-{role}.graph')]
        if previous is not None:
            argv += ['--previous-inputs', str(previous)]
        for key in ('ca_file', 'cert_file', 'key_file'):
            if selection.get(key):
                argv += ['--' + key.replace('_', '-'), selection[key]]
        as_runtime_user(*argv)
        record = inputs / 'TYPED_FACTS.json'
        record.write_text(json.dumps(selection, indent=2) + '\n')
        record.chmod(0o600)
        owned(record)
    collector = desired.get('retrieval_health')
    if collector is not None:
        # The memory installation picks the journal directory; the inputs carry
        # only the operator's opt-in and sample rate.
        frontend = inputs / 'frontend.json'
        configured = json.loads(frontend.read_text())
        configured.setdefault('legacy', {})['retrieval_health'] = collector
        frontend.write_text(json.dumps(configured, indent=2) + '\n')
        frontend.chmod(0o600)
        owned(frontend)
        record = inputs / 'RETRIEVAL_HEALTH.json'
        record.write_text(json.dumps(collector, indent=2) + '\n')
        record.chmod(0o600)
        owned(record)


def prune_retired_qdrant_collections(old_db: Path, new_db: Path) -> int:
    """Best-effort cleanup of orphaned Qdrant collections when a re-prepare rotates namespace."""
    try:
        old_cfg = json.loads(old_db.read_text()).get('qdrant') or {}
        new_cfg = json.loads(new_db.read_text()).get('qdrant') or {}
    except (OSError, ValueError):
        return 0
    old_ns = old_cfg.get('namespace')
    new_ns = new_cfg.get('namespace')
    if not isinstance(old_ns, str) or not old_ns or not isinstance(new_ns, str) or old_ns == new_ns:
        return 0
    endpoint_env = new_cfg.get('endpoint_env') or old_cfg.get('endpoint_env') or 'AIMEE_QDRANT_URL'
    url = (os.environ.get(endpoint_env) or '').rstrip('/')
    if not url:
        return 0
    key_env = new_cfg.get('api_key_env') or old_cfg.get('api_key_env') or ''
    key = os.environ.get(key_env, '') if key_env else ''
    headers = {'api-key': key} if key else {}
    old_prefix = f"aims_{old_ns.replace('-', '')}_"
    deleted = 0
    try:
        import urllib.request
        req = urllib.request.Request(f'{url}/collections', headers=headers)
        with urllib.request.urlopen(req, timeout=10) as resp:
            cols = [c['name'] for c in json.loads(resp.read()).get('result', {}).get('collections', [])]
        for name in cols:
            if name.startswith(old_prefix):
                dreq = urllib.request.Request(f'{url}/collections/{name}', headers=headers, method='DELETE')
                with urllib.request.urlopen(dreq, timeout=15) as dresp:
                    if dresp.status == 200:
                        deleted += 1
    except Exception as exc:
        log(f'warning: could not prune retired Qdrant collections for namespace {old_ns}: {exc}')
        return deleted
    if deleted:
        log(f'pruned {deleted} retired Qdrant collection(s) for namespace {old_ns}')
    return deleted


def switch_configuration(prefix: Path, installed: Path) -> None:
    """Point the kept state at the re-prepared configuration; the old one stays until this succeeds."""
    stamp = time.strftime('%Y%m%dT%H%M%S', time.gmtime())
    fresh, retired = installed / 'etc.new', installed / f'etc.retired-{stamp}'
    if fresh.exists():
        shutil.rmtree(fresh)
    shutil.copytree(prefix / 'etc', fresh, symlinks=False)
    for path in [fresh, *fresh.rglob('*')]:
        if path.is_dir():
            path.chmod(0o700)
        owned(path)
    identity = {'schema_version': 1, 'role': json.loads((prefix / 'overlay-manifest.json').read_text())['role'],
                'manifest_sha256': sha256(prefix / 'overlay-manifest.json')}
    marker = installed / 'installation.json'
    pending = installed / 'installation.json.new'
    pending.write_text(json.dumps(identity, indent=2) + '\n')
    pending.chmod(0o600)
    owned(pending)
    (installed / 'etc').rename(retired)
    fresh.rename(installed / 'etc')
    pending.rename(marker)
    prune_retired_qdrant_collections(retired / 'database.json', installed / 'etc' / 'database.json')
    shutil.rmtree(retired)


def placeholder(installed: Path, prefix: Path) -> None:
    """Mount points only: the application's volume mounts need both ends to exist.

    The application mounts three home subdirectories onto three directories of
    the read-only memory volume. With no installation, empty ones stand in.
    """
    if (installed / 'installation.json').is_file():
        log('provisioning is off; the existing memory installation is left as it is and stays active')
        return
    for base in (installed, prefix):
        for name in MUTABLE:
            path = base / name
            path.mkdir(mode=0o700, parents=True, exist_ok=True)
            owned(path)
        owned(base)
        base.chmod(0o700)


def remove_placeholder(installed: Path) -> None:
    """Drop empty mount points left by a run with provisioning off; never anything holding files."""
    if not installed.exists():
        return
    if installed.is_symlink() or any(path.is_file() or path.is_symlink() for path in installed.rglob('*')):
        raise Refused(f'{installed} holds files but no installation record; restore the home volume from backup '
                      'or move that directory away deliberately')
    shutil.rmtree(installed)


def provision(role: str, health: dict | None = None) -> str:
    prefix, installed = ROOT / role, HOME / 'private-memory' / role
    inputs = HOME / 'private-memory' / f'inputs-{role}'
    if not HOME.is_dir() or not ROOT.is_dir():
        raise Refused(f'{HOME} and {ROOT} must be mounted volumes')
    parent = HOME / 'private-memory'
    parent.mkdir(mode=0o700, exist_ok=True)
    owned(parent)
    embedded = os.environ.get('AIMEE_DEPLOYMENT_PROFILE') == 'embedded'
    if not embedded:
        shutil.chown(ROOT, RUNTIME_USER, RUNTIME_USER)
    else:
        if os.geteuid() == 0:
            os.chown(ROOT, 0, 0)
        os.chmod(ROOT, 0o755)

    if os.environ.get('AIMEE_MEMORY_PROVISION', 'on') == 'off':
        placeholder(installed, prefix)
        return 'off'
    if not (BUNDLE / 'provision/prepare.py').is_file():
        raise Refused('this image carries no memory bundle for its platform, so memory cannot be provisioned; '
                      'set AIMEE_MEMORY_PROVISION=off to run this instance without memory')
    recorded = recorded_policy(inputs)
    desired = desired_policy(role, recorded, served_accounts(role, os.environ.get('AIMEE_MEMORY_ACCOUNTS'), HOME),
                             health, os.environ.get('AIMEE_MEMORY_SHARED_SCOPES') or None)
    if not (installed / 'installation.json').is_file():
        # Nothing is stored yet, so the memory identity may be created or recreated freely.
        remove_placeholder(installed)
        for stale in (prefix, inputs):
            if stale.exists():
                shutil.rmtree(stale)
        write_inputs(role, inputs, desired, health, None)
        log(f'memory identity created for {role}; accounts: {", ".join(desired["accounts"])}; '
            + (f'shared scopes: {", ".join(desired["shared_scopes"])}; ' if desired['shared_scopes'] else '')
            + 'vector retrieval: '
            + ('on' if desired['embedding_provider_identity_digest'] else 'off (no embedder identity supplied)'))
        if embedded and os.geteuid() == 0:
            shutil.chown(ROOT, RUNTIME_USER, RUNTIME_USER)
        try:
            prepare(role, prefix, inputs, None)
        finally:
            if embedded:
                if os.geteuid() == 0:
                    os.chown(ROOT, 0, 0)
                os.chmod(ROOT, 0o755)
        install_home(prefix)
        return 'fresh'
    if recorded is None:
        raise Refused(f'{inputs} is missing, so the installation cannot be verified or re-prepared; '
                      'restore the home volume from backup')

    prepared = (prefix / 'overlay-manifest.json').is_file()
    reasons = stale_reasons(prefix, role) if prepared else ['no prepared installation in the memory volume']
    if embedded and prepared:
        try:
            manifest_doc = json.loads((prefix / 'overlay-manifest.json').read_text())
            if not isinstance(manifest_doc.get('image_packaging'), dict):
                reasons.append('embedded host manifest requires root-owned image packaging seal')
        except (OSError, ValueError):
            reasons.append('overlay-manifest.json unreadable')
    reasons += [f'{change} changed' for change in policy_changes(recorded, desired)]
    registry_changed = pam_registry_changed(role, inputs)
    if registry_changed:
        reasons.append('live PAM account activation policy changed')
    if not reasons:
        install_home(prefix)
        if embedded and not application_running(role):
            sync_embedded_host_state(prefix, installed)
        return 'current'

    # Stored memory exists and the installation has to change. Keep the node,
    # the owner and the data; regenerate everything derived from them.
    running = application_running(role)
    if running and prepared and not stale_reasons(prefix, role):
        # Only the requested policy differs (for example a browser login created
        # while the stack ran). The installation is still valid for the running
        # application, so a repeated `up` succeeds and the change waits for the
        # next start instead of failing the command.
        log('memory installation is current; ' + '; '.join(reasons[:4])
            + ' and takes effect at the next start (docker compose down, then up)')
        install_home(prefix)
        return 'deferred'
    log('memory installation has to be re-prepared: ' + '; '.join(reasons[:4]))
    if running:
        raise Refused('the application is still running; stop it (docker compose down) and start again '
                      'so the memory installation can be updated')
    regenerated = None
    if policy_changes(recorded, desired) or registry_changed:
        regenerated = parent / f'inputs-{role}.new'
        if regenerated.exists():
            shutil.rmtree(regenerated)
        write_inputs(role, regenerated, desired, health, recorded['node'], inputs)
    retired = ROOT / f'.retired-{role}'
    if embedded and retired.exists() and not _any_state_has_files(prefix) and _any_state_has_files(retired):
        log(f'preserving live state from interrupted previous upgrade in {retired}')
        if prefix.exists():
            shutil.rmtree(prefix)
    else:
        if embedded and _any_state_has_files(prefix):
            # Snapshot live bare-metal host state into <home>/private-memory/<role>/state
            # before replacing the prefix so --adopt-source-owner and crash recovery both
            # see the current native-db and erasure-authority state.
            sync_embedded_host_state(prefix, installed)
        if retired.exists():
            shutil.rmtree(retired)
        if prefix.exists():
            prefix.rename(retired)
    try:
        if embedded and os.geteuid() == 0:
            shutil.chown(ROOT, RUNTIME_USER, RUNTIME_USER)
        prepare(role, prefix, regenerated or inputs, installed)
    except BaseException:
        if prefix.exists():
            shutil.rmtree(prefix)
        if retired.exists():
            retired.rename(prefix)
        if regenerated is not None:
            shutil.rmtree(regenerated, ignore_errors=True)
        raise
    finally:
        if embedded:
            if os.geteuid() == 0:
                os.chown(ROOT, 0, 0)
            os.chmod(ROOT, 0o755)
    if embedded:
        seal_embedded_prefix(prefix)
    switch_configuration(prefix, installed)
    if regenerated is not None:
        shutil.rmtree(inputs)
        regenerated.rename(inputs)
    install_home(prefix)
    if embedded:
        sync_embedded_host_state(prefix, installed, retired if retired.exists() else None)
    if retired.exists():
        shutil.rmtree(retired)
    return 'update'


def main() -> int:
    role = os.environ.get('AIMEE_INSTANCE_ROLE', 'server')
    if role not in ('server', 'kb'):
        log(f'fatal: AIMEE_INSTANCE_ROLE must be server or kb, not {role!r}')
        return 2
    if os.geteuid() != 0:
        log('fatal: memory provisioning runs as container root')
        return 2
    try:
        outcome = provision(role, supplied_identity(b'' if sys.stdin.isatty() else sys.stdin.buffer.read(1 << 20)))
    except Refused as error:
        log(f'fatal: {error}')
        return 1
    log({'off': f'memory provisioning is off for {role}; the instance runs without memory unless an '
                'installation already exists',
         'fresh': f'memory installation created for {role}',
         'current': f'memory installation for {role} verified; nothing changed',
         'update': f'memory installation for {role} re-prepared; stored memory kept',
         'deferred': f'memory installation for {role} kept while the application runs'}[outcome])
    return 0


if __name__ == '__main__':
    sys.exit(main())
