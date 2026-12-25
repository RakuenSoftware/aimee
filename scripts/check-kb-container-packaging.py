#!/usr/bin/env python3
"""Enforce the unified application, optional KB and opt-in encrypted store packaging."""
from __future__ import annotations
import argparse
import copy
import posixpath
import re
import sys
from pathlib import Path
import yaml

REQUIRED_DOCKERIGNORE_ENTRIES = {
    ".git",
    ".aimee",
    ".env",
    "build",
    "src/build",
    "frontend/node_modules",
    # Exclude stale host binaries from the build context. This does not hide the
    # multi-stage builder's /src/aimee-kb output, which is created inside the image.
    "/aimee",
    "/aimee-server",
    "/aimee-kb",
    "/aimee-runtime-web",
    "/aimee-gateway",
}

FORBIDDEN_DOCKERIGNORE_ENTRIES = {
    "Dockerfile",
    "compose.yaml",
    "src",
    "src/**",
    "scripts",
    "scripts/**",
}


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def normalized_dockerignore(path: Path) -> set[str]:
    entries: set[str] = set()
    for raw in read(path).splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        negated = line.startswith("!")
        value = line[1:] if negated else line
        rooted = value.startswith("/")
        value = posixpath.normpath(value.rstrip("/"))
        if value == ".":
            continue
        if rooted and not value.startswith("/"):
            value = "/" + value
        entries.add(("!" if negated else "") + value)
    return entries


def missing_patterns(text: str, patterns: dict[str, str]) -> list[str]:
    return [name for name, pattern in patterns.items() if not re.search(pattern, text)]


def present_patterns(text: str, patterns: dict[str, str]) -> list[str]:
    return [name for name, pattern in patterns.items() if re.search(pattern, text)]


def has_compose_interpolation(value: object) -> bool:
    """Return true for Compose $VAR/${VAR}; $$ is a literal dollar escape."""
    text = str(value)
    index = 0
    while index < len(text):
        if text[index] != "$":
            index += 1
            continue
        if index + 1 < len(text) and text[index + 1] == "$":
            index += 2
            continue
        if index + 1 < len(text) and (text[index + 1] == "{" or re.match(r"[A-Za-z_]", text[index + 1])):
            return True
        index += 1
    return False


if yaml is not None:
    class UniqueKeySafeLoader(yaml.SafeLoader):
        """SafeLoader that rejects duplicate lexical mapping keys before merge resolution."""


    def _construct_unique_mapping(loader: UniqueKeySafeLoader, node: yaml.MappingNode, deep: bool = False):
        seen: set[tuple[str, str]] = set()
        for key_node, _ in node.value:
            if str(key_node.value) == "<<" or key_node.tag == "tag:yaml.org,2002:merge":
                raise yaml.constructor.ConstructorError(
                    "while constructing a mapping",
                    node.start_mark,
                    "YAML merge keys are unsupported by this fail-closed packaging gate",
                    key_node.start_mark,
                )
            identity = (key_node.tag, str(key_node.value))
            if identity in seen:
                raise yaml.constructor.ConstructorError(
                    "while constructing a mapping",
                    node.start_mark,
                    f"duplicate mapping key {key_node.value!r}",
                    key_node.start_mark,
                )
            seen.add(identity)
        return yaml.SafeLoader.construct_mapping(loader, node, deep=deep)


    UniqueKeySafeLoader.add_constructor(
        yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG, _construct_unique_mapping
    )

# Compose override lists have ordinary list contents. Their replacement semantics
# are checked below against the one approved parent, not silently flattened.
UniqueKeySafeLoader.add_constructor('!override', lambda loader, node: _construct_unique_mapping(loader, node, deep=True) if isinstance(node, yaml.MappingNode) else loader.construct_sequence(node, deep=True))


def parse(text: str) -> dict:
    model = yaml.load(text, Loader=UniqueKeySafeLoader)
    if not isinstance(model, dict):
        raise ValueError('Compose root must be a mapping')
    return model


def port_failures(ports: object) -> list[str]:
    failures = []
    if not isinstance(ports, list) or len(ports) != 2:
        return ['KB must publish exactly its loopback health port and authenticated TLS port']
    seen = set()
    for entry in ports:
        if not isinstance(entry, str):
            failures.append('KB ports require explicit quoted host/published/target strings')
            continue
        # Only the published number is configurable. The interface, target and
        # protocol stay fixed, so operator substitution cannot expose HTTP.
        normalized = re.sub(r'\$\{AIMEE_KB_(?:HEALTH_)?PORT:-([0-9]+)\}', r'\1', entry)
        match = re.fullmatch(r'(?:(127\.0\.0\.1|\[::1\]):)?([0-9]+):(8741|8745)(?:/tcp)?', normalized)
        if not match or not 1 <= int(match[2]) <= 65535:
            failures.append('unsupported KB port publication: ' + entry)
            continue
        host, _, target = match.groups()
        if target == '8741' and host not in ('127.0.0.1', '[::1]'):
            failures.append('KB plaintext health port must remain loopback-only')
        if target in seen:
            failures.append('duplicate KB port publication')
        seen.add(target)
    if seen != {'8741', '8745'}:
        failures.append('KB needs distinct health and TLS publications')
    return failures


MEMORY_ROOT = '/opt/aims-memory'
MEMORY_MUTABLE = ('etc', 'state', 'run')


def role_volumes(volumes: list, role: str) -> list:
    """The Server's mount list as another role must restate it."""
    def rename(value):
        if isinstance(value, str):
            return value.replace(MEMORY_ROOT + '/server', MEMORY_ROOT + '/' + role).replace(
                'private-memory/server', 'private-memory/' + role)
        if isinstance(value, dict):
            return {key: rename(item) for key, item in value.items()}
        return value
    # A KB runs no delegates, so it does not restate the delegate runtime socket.
    return [rename(volume) for volume in volumes
            if not (isinstance(volume, str) and volume.startswith('aimee-delegate-runtime-socket:'))]


def memory_failures(role: str, app: dict, init: dict, model: dict) -> list[str]:
    """Memory is provisioned by a networkless one-shot container and mounted immutable."""
    failures = []
    if init.get('image') != app.get('image') or init.get('entrypoint') != ['/usr/local/bin/aimee-memory-provision']:
        failures.append('memory provisioning must run the application image\'s own provisioning command')
    if init.get('network_mode') != 'none' or init.get('privileged') or init.get('ports') or init.get('cap_add'):
        failures.append('memory provisioning must have no network and no extra privileges')
    if init.get('restart') != 'no' or init.get('user') != 'root':
        failures.append('memory provisioning must be a one-shot root container')
    if init.get('volumes') != ['aimee-memory:' + MEMORY_ROOT, 'aimee-server-home:/var/lib/aimee']:
        failures.append('memory provisioning may mount only the memory volume and the application home')
    if init.get('environment', {}).get('AIMEE_INSTANCE_ROLE') != role:
        failures.append('memory provisioning must name the composition role')
    if app.get('depends_on', {}).get('aimee-memory-init', {}).get('condition') != 'service_completed_successfully':
        failures.append('application must wait for memory provisioning')
    mounts = [volume for volume in app.get('volumes', []) if isinstance(volume, dict)]
    artifacts = {'type': 'volume', 'source': 'aimee-memory', 'target': MEMORY_ROOT, 'read_only': True,
                 'volume': {'nocopy': True}}
    if artifacts not in mounts:
        failures.append('application must mount the provisioned memory artifacts read-only')
    for name in MEMORY_MUTABLE:
        writable = {'type': 'volume', 'source': 'aimee-server-home', 'target': f'{MEMORY_ROOT}/{role}/{name}',
                    'volume': {'nocopy': True, 'subpath': f'private-memory/{role}/{name}'}}
        if writable not in mounts:
            failures.append('application must keep memory ' + name + ' in its home volume')
    if len(mounts) != 1 + len(MEMORY_MUTABLE):
        failures.append('application has an undeclared structured mount')
    if any(str(volume).startswith('aimee-memory:') for volume in app.get('volumes', [])):
        failures.append('application must not mount memory artifacts writable')
    if 'aimee-memory' not in model.get('volumes', {}):
        failures.append('composition must declare the memory artifact volume')
    for name in ('AIMS_MEMORY_BRIDGE_CONFIG', 'AIMEE_MODULE_MANIFEST', 'AIMEE_MODULE_POLICY_DIR'):
        if name in app.get('environment', {}):
            failures.append(name + ' is selected by the entrypoint from the provisioned installation, not Config.Env')
    return failures


DELEGATE_RUNTIME_SOCKET = 'unix:///run/aimee-delegate-runtime/docker.sock'


def delegate_runtime_failures(runtime: dict, base: dict) -> list[str]:
    """The delegate runtime is a private daemon only aimee-server reaches."""
    failures = []
    if runtime.get('ports') or runtime.get('network_mode'):
        failures.append('delegate runtime must publish no ports and keep its own network')
    if runtime.get('networks') != ['delegate-runtime'] or 'delegate-runtime' not in base.get('networks', {}):
        failures.append('delegate runtime must stay on its private delegate-runtime network')
    hosts = [str(arg) for arg in runtime.get('command', []) if str(arg).startswith(('--host', '-H'))]
    if hosts != ['--host=' + DELEGATE_RUNTIME_SOCKET]:
        failures.append('delegate runtime must listen only on its private socket, never TCP')
    for volume in runtime.get('volumes', []):
        if any(secret in str(volume) for secret in ('aimee-store-tls', 'aimee-model-tls', 'aimee-embedding-tls',
                                                    'aimee-synthesis-tls', 'aimee-postgres', 'aimee-memory:')):
            failures.append('delegate runtime must not receive store, model or memory artifact mounts')
    return failures


def composition_failures(base: dict, kb: dict, managed: dict) -> list[str]:
    failures = []
    services = base.get('services', {})
    if set(services) != {'aimee-server', 'aimee-store-db', 'aimee-vectors', 'aimee-embedder', 'aimee-llm',
                         'aimee-memory-init', 'aimee-delegate-runtime'}:
        failures.append('standard composition must install only Server, PostgreSQL, the aims-db vector store, model '
                        'services, one-shot memory provisioning and the private delegate runtime')
        return failures
    # aims-db's vectors: private like PostgreSQL, and persistent.
    vectors = services['aimee-vectors']
    if vectors.get('networks') != ['store'] or vectors.get('ports') or vectors.get('privileged') \
            or vectors.get('network_mode'):
        failures.append('the vector store must stay on the private store network')
    if vectors.get('volumes') != ['aimee-vectors:/qdrant/storage'] or 'aimee-vectors' not in base.get('volumes', {}):
        failures.append('the vector store must keep its vectors in its own persistent volume')
    failures += delegate_runtime_failures(services['aimee-delegate-runtime'], base)
    app, pg = services['aimee-server'], services['aimee-store-db']
    failures += memory_failures('server', app, services['aimee-memory-init'], base)
    env = app.get('environment', {})
    if env.get('AIMEE_INSTANCE_ROLE') != 'server':
        failures.append('base composition must establish Server identity')
    if app.get('build', {}).get('dockerfile') != 'Dockerfile.server':
        failures.append('application must use the unified Dockerfile')
    if pg.get('build', {}).get('dockerfile') != 'Dockerfile.postgres':
        failures.append('PostgreSQL must use the standardized image')
    if pg.get('ports') or pg.get('privileged') or pg.get('network_mode'):
        failures.append('PostgreSQL must stay on its private network with explicit device capabilities')
    if pg.get('networks') != ['store'] or base.get('networks', {}).get('store', {}).get('internal') is not True:
        failures.append('PostgreSQL network must be internal')
    if app.get('depends_on', {}).get('aimee-store-db', {}).get('condition') != 'service_started':
        failures.append('application must unlock PostgreSQL before waiting for SQL health')
    if app.get('depends_on', {}).get('aimee-vectors', {}).get('condition') != 'service_started' \
            or env.get('AIMEE_QDRANT_URL') != 'http://aimee-vectors:6333':
        failures.append('application must reach the aims-db vector store on the private network')
    if env.get('AIMEE_POSTGRES_STORAGE_SOCKET') or pg.get('environment', {}).get('AIMEE_POSTGRES_STORAGE', 'plain') != 'plain':
        failures.append('standard composition must default to plain storage')
    if any(pg.get(key) for key in ('cap_add', 'devices', 'device_cgroup_rules', 'security_opt')):
        failures.append('standard PostgreSQL must require no extra device privileges')
    for name in ('AIMEE_STORE_URL', 'AIMEE_STORE_MIGRATION_URL'):
        if name in env:
            failures.append(name + ' must be supplied through the owning Vault, not Config.Env')
    for required in ('aimee-server-home:/var/lib/aimee', 'aimee-store-tls:/run/aimee-store-tls:ro'):
        if required not in app.get('volumes', []):
            failures.append('application missing required private resource mount ' + required)
    if 'aimee-postgres-encrypted:/var/lib/aimee-postgres' not in pg.get('volumes', []):
        failures.append('PostgreSQL must preserve its existing persistent volume identity')
    if any('/var/lib/postgresql/data' in str(v) for v in pg.get('volumes', [])):
        failures.append('a second data mount would bypass storage mode protection')
    for name in ('aimee-model-tls', 'aimee-embedding-tls', 'aimee-synthesis-tls'):
        options = base.get('volumes', {}).get(name, {}).get('driver_opts', {})
        if options.get('type') != 'tmpfs' or 'mode=0700' not in str(options.get('o', '')):
            failures.append(name + ' must materialize private identities only in tmpfs')
    for service, profile in (('aimee-embedder', 'embedding'), ('aimee-llm', 'synthesis')):
        model = services[service]
        expected = f'aimee-{profile}-tls:/run/aimee-model-tls/{profile}/server:ro'
        if model.get('user') != '1000:1000' or model.get('volumes') != [expected]:
            failures.append(service + ' must receive only its server identity, read-only as uid 1000')
        if model.get('ports') or model.get('network_mode') or model.get('privileged'):
            failures.append(service + ' must remain on the private model network')
    if services['aimee-llm'].get('profiles') != ['synthesis']:
        failures.append('synthesis must remain optional')
    kb_services = kb.get('services', {})
    if set(kb_services) != {'aimee-kb', 'aimee-store-db', 'aimee-vectors', 'aimee-embedder', 'aimee-llm',
                            'aimee-memory-init'}:
        failures.append('KB must use the same PostgreSQL, vector store, model and memory provisioning composition')
    if kb_services.get('aimee-vectors', {}) != {'extends': {'file': 'compose.yaml', 'service': 'aimee-vectors'}}:
        failures.append('KB must inherit the standard vector store')
    role = kb_services.get('aimee-kb', {})
    if role.get('extends') != {'file': 'compose.yaml', 'service': 'aimee-server'}:
        failures.append('KB must inherit the unified application')
    if kb_services.get('aimee-store-db', {}).get('extends') != {'file': 'compose.yaml', 'service': 'aimee-store-db'}:
        failures.append('KB must inherit standardized PostgreSQL')
    if any(name in role for name in ('image', 'entrypoint', 'command', 'network_mode', 'privileged')):
        failures.append('KB must not override the shared image, startup or custody mounts')
    # The memory installation lives at a role-named path, so the KB restates the
    # Server's mounts with exactly that one substitution and nothing else.
    if role.get('volumes') != role_volumes(app.get('volumes', []), 'kb'):
        failures.append('KB mounts must be the Server mounts with only the memory role path changed')
    kb_init = kb_services.get('aimee-memory-init', {})
    if kb_init.get('extends') != {'file': 'compose.yaml', 'service': 'aimee-memory-init'} or set(kb_init) - {'extends', 'environment'} \
            or kb_init.get('environment') != {'AIMEE_INSTANCE_ROLE': 'kb'}:
        failures.append('KB memory provisioning must inherit the standard service and change only its role')
    if role.get('depends_on', {}).get('aimee-memory-init', {}).get('condition') != 'service_completed_successfully':
        failures.append('KB must wait for memory provisioning')
    if 'aimee-memory' not in kb.get('volumes', {}):
        failures.append('KB must declare the memory artifact volume')
    kb_env = role.get('environment', {})
    if kb_env.get('AIMEE_INSTANCE_ROLE') != 'kb' or kb_env.get('AIMEE_KB_MTLS_PORT') != '8745':
        failures.append('KB must establish KB identity and enable authenticated TLS')
    if not str(kb.get('x-aimee-vault', {}).get('AIMEE_KB_API_BEARER_TOKEN', '')).startswith('${AIMEE_KB_API_BEARER_TOKEN:?'):
        failures.append('KB requires an explicit first-boot authority credential')
    if any(name in kb_env for name in ('AIMEE_DB2_URL', 'AIMEE_KB_API_BEARER_TOKEN')):
        failures.append('KB database and authority credentials must enter Vault through stdin')
    if '/v1/health' not in str(role.get('healthcheck', '')):
        failures.append('KB must probe its actual health route')
    failures.extend(port_failures(role.get('ports')))
    if set(managed.get('services', {})) != {'aimee-embedder', 'aimee-llm'}:
        failures.append('wizard may install only model services')
    for service in managed.get('services', {}).values():
        if any('/var/lib/aimee' in str(v) or '/client' in str(v) for v in service.get('volumes', [])):
            failures.append('managed model must not receive the instance Vault or client identities')
    return failures


def check(root: Path) -> list[str]:
    failures = []
    try:
        base, kb, managed = [parse(read(root / p)) for p in ('compose.yaml', 'compose.kb.yaml', 'deploy/container/aimee-managed.compose.yaml')]
        failures.extend(composition_failures(base, kb, managed))
        luks, kb_luks = [parse(read(root / p)) for p in ('compose.luks.yaml', 'compose.kb.luks.yaml')]
        encrypted = luks.get('services', {}).get('aimee-store-db', {})
        if encrypted.get('environment', {}).get('AIMEE_POSTGRES_STORAGE') != 'luks' or encrypted.get('cap_add') != ['SYS_ADMIN']:
            failures.append('LUKS opt-in must explicitly select encrypted storage and its capability')
        if set(encrypted.get('devices', [])) != {'/dev/mapper/control:/dev/mapper/control', '/dev/loop-control:/dev/loop-control'}:
            failures.append('LUKS opt-in must attach the required control devices')
        if kb_luks.get('services', {}).get('aimee-store-db', {}).get('extends') != {'file': 'compose.luks.yaml', 'service': 'aimee-store-db'}:
            failures.append('KB LUKS must inherit the same storage settings')
        for role, model in (('server', luks), ('kb', kb_luks)):
            owner = model.get('services', {}).get('aimee-' + role, {})
            if owner.get('environment', {}).get('AIMEE_POSTGRES_STORAGE_SOCKET') != '/run/aimee-postgres/storage.sock' or 'aimee-postgres-control:/run/aimee-postgres:ro' not in owner.get('volumes', []):
                failures.append(role + ' LUKS must attach its Vault unlock socket')
        for path in sorted(root.glob('compose*.yaml')):
            model = parse(read(path))
            for name, service in model.get('services', {}).items():
                if not isinstance(service, dict) or any(v is None for v in service.values()):
                    failures.append(path.name + ': empty service configuration ' + name)
        app = read(root / 'Dockerfile.server')
        if read(root / 'Dockerfile') != app:
            failures.append('default Dockerfile must build the same unified application')
        for binary in ('aimee-server', 'aimee-kb', 'aimee-kb-worm'):
            if not re.search(r'COPY\s+--from=build\s+/src/' + binary + r'\s+/usr/local/bin/' + binary, app):
                failures.append('unified image missing ' + binary)
        pg = read(root / 'Dockerfile.postgres')
        for requirement in ('cryptsetup-bin', 'postgresql-18-pgvector', 'postgres-secure-entrypoint.sh', 'aimee-postgres-storage'):
            if requirement not in pg:
                failures.append('standard PostgreSQL image missing ' + requirement)
        if 'postgresql-${PG_MAJOR}' in app or re.search(r'(?m)^USER\s+postgres', app):
            failures.append('application must not contain its own PostgreSQL engine')
        entries = normalized_dockerignore(root / '.dockerignore')
        failures += ['.dockerignore missing ' + e for e in sorted(REQUIRED_DOCKERIGNORE_ENTRIES - entries)]
        hidden = {e.lstrip('/') for e in entries if not e.startswith('!')}
        failures += ['.dockerignore hides required build input ' + e for e in sorted(FORBIDDEN_DOCKERIGNORE_ENTRIES & hidden)]
        defaults = parse(read(root / 'deploy/container/aimee-server-remote-writes.yaml'))
        if defaults.get('aimee', {}).get('api', {}).get('remote_writes') != 'off':
            failures.append('Server default remote_writes must remain off')
        tls = read(root / 'src/server/auth/server_tls.c')
        if not all(marker in tls for marker in ('"%s/tls/server.crt"', 'config_default_dir()', 'pki_ensure_self_signed_server_cert')):
            failures.append('Server TLS identity must remain rooted in its own home')
    except (OSError, ValueError, yaml.YAMLError, TypeError, KeyError) as exc:
        failures.append('invalid packaging input: ' + str(exc))
    return failures


def plant_test(root: Path) -> int:
    base, kb, managed = [parse(read(root / p)) for p in ('compose.yaml', 'compose.kb.yaml', 'deploy/container/aimee-managed.compose.yaml')]
    plants = [
        ('base installs KB', lambda b,k,m: b['services'].update({'aimee-kb': {}})),
        ('bypassed storage protection', lambda b,k,m: b['services']['aimee-store-db']['volumes'].append('plaintext:/var/lib/postgresql/data')),
        ('default requires LUKS devices', lambda b,k,m: b['services']['aimee-store-db'].update(devices=['/dev/loop-control'])),
        ('default requires LUKS unlock', lambda b,k,m: b['services']['aimee-server']['environment'].update(AIMEE_POSTGRES_STORAGE_SOCKET='/run/aimee-postgres/storage.sock')),
        ('wrong role', lambda b,k,m: k['services']['aimee-kb']['environment'].update(AIMEE_INSTANCE_ROLE='server')),
        ('PG health deadlock', lambda b,k,m: b['services']['aimee-server']['depends_on']['aimee-store-db'].update(condition='service_healthy')),
        ('disabled database TLS', lambda b,k,m: b['services']['aimee-server']['environment'].update(AIMEE_STORE_URL='host=pg password=leaked sslmode=disable')),
        ('persistent model keys', lambda b,k,m: b['volumes']['aimee-model-tls'].update(driver_opts={'type':'none'})),
        ('model obtains client key', lambda b,k,m: b['services']['aimee-llm']['volumes'].append('client:/run/client')),
        ('wizard installs KB', lambda b,k,m: m['services'].update({'aimee-kb': {}})),
        ('KB bypasses unified image', lambda b,k,m: k['services']['aimee-kb'].update(image='other')),
        ('memory provisioning has network', lambda b,k,m: b['services']['aimee-memory-init'].pop('network_mode')),
        ('memory provisioning runs another command', lambda b,k,m: b['services']['aimee-memory-init'].update(entrypoint=['/bin/sh'])),
        ('memory provisioning sees the database', lambda b,k,m: b['services']['aimee-memory-init']['volumes'].append('aimee-postgres-encrypted:/pg')),
        ('application does not wait for memory', lambda b,k,m: b['services']['aimee-server']['depends_on'].pop('aimee-memory-init')),
        ('memory artifacts writable', lambda b,k,m: [v for v in b['services']['aimee-server']['volumes'] if isinstance(v, dict) and v['target'] == '/opt/aims-memory'][0].pop('read_only')),
        ('memory state outside home', lambda b,k,m: [v for v in b['services']['aimee-server']['volumes'] if isinstance(v, dict) and v['target'].endswith('/state')][0].update(source='aimee-memory')),
        ('memory route pinned in Config.Env', lambda b,k,m: b['services']['aimee-server']['environment'].update(AIMS_MEMORY_BRIDGE_CONFIG='/x')),
        ('KB adds a custody mount', lambda b,k,m: k['services']['aimee-kb']['volumes'].append('other:/var/lib/other')),
        ('KB keeps Server memory path', lambda b,k,m: k['services']['aimee-kb'].update(volumes=copy.deepcopy(b['services']['aimee-server']['volumes']))),
        ('KB provisions as Server', lambda b,k,m: k['services']['aimee-memory-init'].update(environment={'AIMEE_INSTANCE_ROLE': 'server'})),
        ('delegate runtime publishes a port', lambda b,k,m: b['services']['aimee-delegate-runtime'].update(ports=['2375:2375'])),
        ('delegate runtime listens on TCP', lambda b,k,m: b['services']['aimee-delegate-runtime']['command'].append('--host=tcp://0.0.0.0:2375')),
        ('delegate runtime joins the store network', lambda b,k,m: b['services']['aimee-delegate-runtime'].update(networks=['delegate-runtime', 'store'])),
        ('delegate runtime sees the database', lambda b,k,m: b['services']['aimee-delegate-runtime']['volumes'].append('aimee-postgres-encrypted:/pg')),
        ('delegate runtime gets model keys', lambda b,k,m: b['services']['aimee-delegate-runtime']['volumes'].append('aimee-model-tls:/run/m')),
        ('KB adds the delegate socket', lambda b,k,m: k['services']['aimee-kb']['volumes'].append('aimee-delegate-runtime-socket:/run/aimee-delegate-runtime')),
    ]
    for name, mutate in plants:
        b,k,m = copy.deepcopy((base,kb,managed)); mutate(b,k,m)
        if not composition_failures(b,k,m):
            raise AssertionError('missed mutation: ' + name)
    for port in ('8741:8741', '[::]:8741:8741', '0.0.0.0:8741:8741', '127.0.0.1:8700-8750:8700-8750', '${HOST}:8741:8741', 8741, {'target':8741,'published':8741}):
        if not port_failures([port, '8745:8745']):
            raise AssertionError('missed unsafe port: ' + str(port))
    for good in ('127.0.0.1:18741:8741', '[::1]:8741:8741', '127.0.0.1:${AIMEE_KB_HEALTH_PORT:-8741}:8741'):
        if port_failures([good, '${AIMEE_KB_PORT:-8745}:8745']):
            raise AssertionError('rejected valid loopback port: ' + good)
    for invalid in ('services:\n  x: {}\n  x: {}\n', 'services:\n  x: {<<: {image: malicious}}\n'):
        try:
            parse(invalid)
        except yaml.YAMLError:
            pass
        else:
            raise AssertionError('ambiguous YAML accepted')
    print('container-packaging: mutation tests passed')
    return 0


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--plant-test', action='store_true')
    args = parser.parse_args()
    if args.plant_test:
        raise SystemExit(plant_test(args.root.resolve()))
    failures = check(args.root.resolve())
    for failure in failures:
        print('container-packaging: ' + failure, file=sys.stderr)
    if not failures:
        print('container-packaging: unified application and optional encrypted store checks passed')
    raise SystemExit(bool(failures))
