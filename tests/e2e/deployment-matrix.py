#!/usr/bin/env python3
"""Fresh, isolated Docker release topologies using the shipped compositions.

T1: shared KB. T2: standalone Server enrolled into a separately deployed KB.
T3: KB-free Server. Images must already exist locally. All created containers,
networks and volumes belong to a random project and are removed unless --keep.
Credentials remain in memory and test output contains verdicts only.
"""
import contextlib
import select
import argparse
import hashlib
import importlib.util
import inspect
import json
import os
import re
from pathlib import Path
import secrets
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]


def command(*argv, env=None, data=None, timeout=300):
    result = subprocess.run(argv, cwd=ROOT, env=env, input=data, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    if result.returncode:
        # Never echo input, environment, command arguments or container logs:
        # an enrollment token or bootstrap password may be present there.
        categories = ('no space left on device', 'port is already allocated',
                      'permission denied', 'no such image', 'failed to mount',
                      'invalid mount', 'invalid spec', 'address already in use',
                      'not found', 'unhealthy', 'operation not permitted')
        reason = next((value for value in categories if value in result.stderr.lower()), 'unclassified')
        state = re.search(r'^ERROR:\s+([0-9A-Z]{5})\s*$', result.stderr, re.MULTILINE)
        if state:
            reason = 'sqlstate_' + state.group(1)
        # Command shape and fixed categories reveal the failing phase without
        # emitting potentially credential-bearing arguments or Docker output.
        operation = next((value for value in argv[1:]
                          if value in ('up', 'config', 'inspect', 'exec', 'run', 'restart', 'down')), '')
        # A gate is `python3 <repo script> ...`: the script's file name is fixed
        # by this file, never caller data, and says which gate failed.
        if Path(argv[0]).name.startswith('python') and len(argv) > 1 and str(argv[1]).endswith('.py'):
            operation = Path(str(argv[1])).name
            if '--output' in argv:
                try:
                    out_path = Path(str(argv[argv.index('--output') + 1]))
                    if out_path.is_file():
                        data_obj = json.loads(out_path.read_text())
                        rows = data_obj.get('checks', []) if isinstance(data_obj, dict) else data_obj
                        failed = [r for r in rows if isinstance(r, dict) and r.get('passed') is False and isinstance(r.get('name'), str)]
                        if failed:
                            r = failed[-1]
                            meta = {k: r[k] for k in ('http_status', 'error_category', 'provider_requests',
                                                      'observed_status', 'expected_status', 'expected_error')
                                    if k in r and type(r[k]) in (int, str)}
                            detail = f' {meta}' if meta else ''
                            reason = f'failed_check={r["name"]}{detail}'
                except Exception:
                    pass
        raise RuntimeError(f'{Path(argv[0]).name} {operation} failed with exit {result.returncode} ({reason})')
    return result.stdout.strip()


REFERENCE_TARGET = '/opt/aimee-test-memory-reference/aimee-module-memory'


def safe_readiness_payload(role, status_code, payload):
    """Project only fixed readiness keys, enums and booleans; never error text."""
    result = {'status_code': status_code if type(status_code) is int and 100 <= status_code <= 599 else -1}
    if not isinstance(payload, dict):
        return result
    value = payload.get('status')
    result['status'] = value if value in ('ok', 'degraded', 'unknown', 'error') else 'unknown'
    reasons = {'no readiness provider registered': 'provider_absent',
               'readiness provider returned an invalid status': 'provider_status_invalid',
               'readiness provider wrote no body': 'provider_body_absent',
               'readiness provider returned 200 without ready:true': 'provider_success_contradiction',
               'readiness provider returned 503 with ready:true': 'provider_failure_contradiction'}
    if 'reason' in payload:
        value = payload['reason']
        result['reason_category'] = reasons.get(value, 'unknown') if isinstance(value, str) else 'unknown'
    for key in ('ready', 'capture_ok', 'postgres_ok', 'knowledge_tables_ok',
                'pgvec_ok', 'pgvec_collection_ok', 'embed_ok'):
        if type(payload.get(key)) is bool:
            result[key] = payload[key]
    dependencies = payload.get('dependencies')
    if isinstance(dependencies, dict):
        result['dependencies'] = {key: dependencies[key] if dependencies.get(key) in
                                  ('ok', 'disabled', 'fail', 'unknown') else 'unknown'
                                  for key in ('db1', 'kb', 'retrieval', 'modules')}
    diagnostics = payload.get('diagnostics')
    if isinstance(diagnostics, dict):
        allowed = {
            'failed_boundary': ('', 'unknown', 'kb_transport', 'kb_store', 'kb_schema',
                                'pgvector', 'vector_collection', 'embedder', 'kb_breaker',
                                'local_store', 'modules', 'audit_capacity'),
            'breaker_state': ('', 'unknown', 'disabled', 'open', 'closed', 'half_open'),
            'missing_module': ('', 'unknown', 'config', 'postgres', 'memory', 'learning', 'routing', 'delegates',
                               'tools', 'workspace', 'git', 'skills', 'response-composition', 'runtime-web'),
        }
        result['diagnostics'] = {key: diagnostics.get(key) if diagnostics.get(key) in values
                                 else 'unknown' for key, values in allowed.items()}
    pool = payload.get('pool')
    if isinstance(pool, dict):
        result['pool'] = {key: pool[key] for key in ('size', 'in_use', 'waiters',
                          'lease_timeouts', 'stuck', 'poisoned')
                          if type(pool.get(key)) is int and 0 <= pool[key] <= 2147483647}
        if type(pool.get('available')) is bool:
            result['pool']['available'] = pool['available']
    return result


def safe_startup_log_summary(text):
    """Counts of known messages/components only, including logs with no listener."""
    text = text[-262144:]
    lower = text.lower()
    messages = ('config module unavailable', 'module bus failed', 'memory module unavailable',
                'memory capability unavailable', 'ring: attach denied', 'capability absent',
                'kb_store not ready', 'vault initialization failed',
                'operator authority/status unavailable', 'http listener failed',
                'startup rejected', 'permission denied', 'connection refused')
    components = ('ready', 'vault', 'kb_http', 'config', 'event-bus', 'commands')
    return {'sample_characters': len(text),
            'messages': {name: lower.count(name) for name in messages},
            'components': {name: len(re.findall(r'\b(?:ERROR|WARN|INFO|DEBUG)\s+' +
                           re.escape(name) + r':', text)) for name in components}}


def safe_container_state(state):
    if not isinstance(state, dict):
        state = {}
    health = state.get('Health', {})
    if not isinstance(health, dict):
        health = {}
    integer = lambda value: value if type(value) is int and -2147483648 <= value <= 2147483647 else -1
    records = health.get('Log', [])
    if not isinstance(records, list):
        records = []
    return dict(status=state.get('Status') if state.get('Status') in
                ('created', 'running', 'paused', 'restarting', 'removing', 'exited', 'dead') else 'unknown',
                health=health.get('Status') if health.get('Status') in
                ('healthy', 'unhealthy', 'starting') else 'absent',
                exit_code=integer(state.get('ExitCode')), oom_killed=state.get('OOMKilled') is True,
                health_failing_streak=integer(health.get('FailingStreak')),
                health_exit_codes=[integer(row.get('ExitCode')) for row in records[-8:]
                                   if isinstance(row, dict)])


def container_readiness_probe(stack):
    # Sanitize inside the container: HTTP bodies and source logs never leave it.
    code = ('import http.client,json,socket,sys,pathlib,re\n' +
            inspect.getsource(safe_readiness_payload) + '\n' +
            inspect.getsource(safe_startup_log_summary) + '\n' + r'''
role = sys.argv[1]
result = {'transport': 'io_error'}
connection = None
try:
    if role == 'server':
        class UnixConnection(http.client.HTTPConnection):
            def connect(self):
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.settimeout(4)
                self.sock.connect('/var/lib/aimee/aimee-http.sock')
        connection = UnixConnection('localhost', timeout=4)
        path = '/v1/ready'
    else:
        connection = http.client.HTTPConnection('127.0.0.1', 8741, timeout=4)
        path = '/v1/health'
    connection.request('GET', path)
    response = connection.getresponse()
    raw = response.read(65537)
    result = {'transport': 'http', 'status_code': response.status}
    if len(raw) > 65536:
        result['transport'] = 'response_too_large'
    else:
        try:
            result.update(safe_readiness_payload(role, response.status, json.loads(raw)))
            result['json_valid'] = True
        except (ValueError, UnicodeError):
            result['json_valid'] = False
except FileNotFoundError:
    result = {'transport': 'socket_missing'}
except ConnectionRefusedError:
    result = {'transport': 'connection_refused'}
except PermissionError:
    result = {'transport': 'permission_denied'}
except TimeoutError:
    result = {'transport': 'timeout'}
except (OSError, http.client.HTTPException):
    result = {'transport': 'io_error'}
finally:
    if connection:
        connection.close()
try:
    result['server_socket_present'] = pathlib.Path('/var/lib/aimee/aimee-http.sock').is_socket()
except OSError:
    result['server_socket_present'] = False
log = pathlib.Path('/var/lib/aimee/server.log')
result['server_file_log'] = {'present': False}
try:
    with log.open('rb') as stream:
        stream.seek(0, 2)
        size = stream.tell()
        stream.seek(max(0, size - 262144))
        sample = stream.read(262144).decode('utf-8', errors='replace')
    result['server_file_log'] = dict(safe_startup_log_summary(sample), present=True,
                                    truncated=size > 262144)
except OSError:
    pass
print(json.dumps(result))
''')
    try:
        result = json.loads(command('docker', 'exec', stack.application, 'python3', '-c',
                                    code, stack.role, timeout=15))
        return result if isinstance(result, dict) else {'transport': 'probe_unavailable'}
    except (OSError, subprocess.SubprocessError, RuntimeError, ValueError, TypeError):
        return {'transport': 'probe_unavailable'}


def validate_reference_owner(path):
    """Accept only the explicitly pinned, external test implementation."""
    path = Path(path).absolute()
    expected = json.loads((ROOT / 'tests/fixtures/legacy-memory-owner.json').read_text())
    sidecar = Path(str(path) + '.json')
    if (path.is_symlink() or not path.is_file() or not os.access(path, os.X_OK)
            or sidecar.is_symlink() or not sidecar.is_file()):
        raise ValueError('reference owner must be a regular executable with provenance')
    actual = json.loads(sidecar.read_text())
    if any(actual.get(key) != value for key, value in expected.items()):
        raise ValueError('reference owner provenance does not match the frozen fixture')
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if actual.get('binary_sha256') != digest:
        raise ValueError('reference owner binary does not match its provenance')
    return path, dict(expected, binary_sha256=digest)


def reference_overlay(role, image, owner, output, project):
    """Change the selected executable; retain every existing grant capability."""
    path, provenance = validate_reference_owner(owner)
    manifest_target = f'/opt/aimee/module-grants/{role}.modules'
    def metadata(target):
        return command('docker', 'run', '--rm', '--network', 'none', '--read-only',
                       '--entrypoint', 'cat', image, target)
    manifest = metadata(manifest_target).splitlines()
    rows = [i for i, row in enumerate(manifest) if row.split('\t', 1)[0] == 'memory']
    if len(rows) != 1 or len(manifest[rows[0]].split('\t')) != 2:
        raise ValueError('candidate must declare exactly one memory owner')
    previous_executable = manifest[rows[0]].split('\t')[1]
    manifest[rows[0]] = 'memory\t' + REFERENCE_TARGET
    overlays = [('modules', manifest, manifest_target)]
    # The real owner also attaches its PostgreSQL/config and egress callers.
    # Their existing refs/capabilities must attest the same selected executable.
    for name in ('memory', 'memory-postgres', 'memory-egress'):
        target = f'/opt/aimee/module-grants/{role}/{name}.grant'
        grant = metadata(target).splitlines()
        executables = [i for i, row in enumerate(grant) if row.startswith('executable=')]
        if len(executables) != 1 or grant[executables[0]] != 'executable=' + previous_executable:
            raise ValueError('candidate memory manifest and grant disagree')
        grant[executables[0]] = 'executable=' + REFERENCE_TARGET
        overlays.append(('grant' if name == 'memory' else name + '.grant', grant, target))
    mounts = [(path, REFERENCE_TARGET)]
    for name, lines, target in overlays:
        overlay = output.resolve() / (project + '-reference.' + name)
        overlay.write_text('\n'.join(lines) + '\n')
        overlay.chmod(0o644)
        provenance[name + '_sha256'] = hashlib.sha256(overlay.read_bytes()).hexdigest()
        mounts.append((overlay, target))
    (output / (project + '-reference.json')).write_text(json.dumps(provenance, indent=2) + '\n')
    # JSON scalars are valid YAML and preserve paths containing spaces/colons.
    return '    volumes:\n' + ''.join(
        '      - type: bind\n        source: ' + json.dumps(str(source)) +
        '\n        target: ' + json.dumps(target) + '\n        read_only: true\n'
        for source, target in mounts)


class Stack:
    def __init__(self, role, env, output, reference_memory_owner=None):
        self.role = role
        self.project = 'aimee-e2e-' + role + '-' + uuid.uuid4().hex[:10]
        self.env = dict(env)
        # Direct users, including the KB recreation gate, need the same cap
        # as topology runs. Preserve an explicit operator ceiling.
        if not self.env.get('AIMEE_PROVIDER_CONTEXT_LIMITS'):
            self.env['AIMEE_PROVIDER_CONTEXT_LIMITS'] = json.dumps(dict(schema_version=1, max_request_bytes=65536))
        self.env['AIMEE_KB_API_BEARER_TOKEN'] = 'scope:service:aimee-server:' + secrets.token_hex(32)
        self.service_identity = 'scope:service:aimee-server:' + secrets.token_hex(32)
        self.env['AIMEE_KB_HOST'] = 'aimee-kb'
        for kind in ('ADMIN', 'MIGRATOR', 'RUNTIME'):
            self.env[f'AIMEE_STORE_{kind}_PASSWORD'] = secrets.token_hex(24)
        # The frozen reference owner is selected through the image's public
        # module manifest. Leave the shipped memory unprovisioned for those
        # runs so that manifest, and therefore the reference, is what serves.
        if reference_memory_owner:
            self.env['AIMEE_MEMORY_PROVISION'] = 'off'
        self.file = 'compose.kb.yaml' if role == 'kb' else 'compose.yaml'
        self.application = f'{self.project}-aimee-{role}-1'
        self.postgres = f'{self.project}-aimee-store-db-1'
        self.embedder = f'{self.project}-aimee-embedder-1'
        self.output = output
        # Tests reach applications over their private network or container
        # loopback. Do not bind host sockets: multiple ephemeral port-zero
        # mappings can collide on newer Docker daemons, especially mixed
        # loopback and wildcard bindings. Keep the production service intact.
        self.network_override = output.resolve() / (self.project + '-network.yaml')
        reference = (reference_overlay(role, env['AIMEE_APPLICATION_IMAGE'],
                     reference_memory_owner, output, self.project)
                     if reference_memory_owner else '')
        self.network_override.write_text(
            'services:\n  aimee-' + role + ':\n    ports: !reset []\n' +
            ('    environment:\n      AIMEE_MEMORY_HEALTH_ENABLED: \"1\"\n'
             if role == 'server' and env.get('AIMEE_MEMORY_HEALTH_FIXTURE') == '1' else '') + reference)

    def compose_args(self):
        encryption = ('-f', 'compose.kb.luks.yaml' if self.role == 'kb' else 'compose.luks.yaml') if self.env.get('AIMEE_POSTGRES_STORAGE') == 'luks' else ()
        return ('--env-file', '/dev/null', '-p', self.project, '-f', self.file,
                *encryption, '-f', str(self.network_override))

    def compose(self, *args):
        if args and args[0] == 'down' and self.role == 'server':
            # Enrollment joins the independently owned KB to this Server's
            # network. Compose cannot remove that network while the peer is
            # attached, even after it removes every Server-owned container.
            network = self.project + '_default'
            inspected = subprocess.run(('docker','network','inspect',network),
                stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,timeout=30)
            if inspected.returncode == 0:
                for identity,peer in json.loads(inspected.stdout)[0].get('Containers',{}).items():
                    name = peer.get('Name','')
                    if name.startswith('aimee-e2e-kb-') and name.endswith('-aimee-kb-1'):
                        command('docker','network','disconnect',network,identity)
        return command('docker', 'compose', *self.compose_args(), *args, env=self.env)

    def pull_published(self):
        # Published images this tree does not build, since the stack starts with
        # --pull never: the vector store aims-db projects into (both roles) and
        # the Server's private delegate runtime (a KB runs no delegates).
        services = ['aimee-vectors'] + (['aimee-delegate-runtime'] if self.role == 'server' else [])
        for attempt in range(1, 6):
            try:
                self.compose('pull', '--quiet', *services)
                return
            except Exception:
                if attempt == 5:
                    raise
                time.sleep(attempt * 5)

    def start(self):
        self.pull_published()
        command('python3', str(ROOT / 'scripts/compose-vault-init.py'),
                *self.compose_args(), 'up', env=self.env)
        self.compose('up', '-d', '--no-build', '--pull', 'never')
        bindings = json.loads(command('docker', 'inspect', '--format',
                                      '{{json .HostConfig.PortBindings}}', self.application))
        if bindings:
            raise RuntimeError('isolated topology unexpectedly published a host port')
        entries = json.loads(command('docker', 'inspect', '--format', '{{json .Config.Env}}', self.application))
        actual = next((entry.split('=', 1)[1] for entry in entries
                       if entry.startswith('AIMEE_PROVIDER_CONTEXT_LIMITS=')), '')
        if not actual or json.loads(actual) != json.loads(self.env['AIMEE_PROVIDER_CONTEXT_LIMITS']):
            raise RuntimeError('candidate application did not receive the provider byte ceiling')
        host = json.loads(command('docker', 'inspect', '--format', '{{json .HostConfig}}', self.postgres))
        if self.env.get('AIMEE_POSTGRES_STORAGE', 'plain') == 'plain':
            if any(host.get(key) for key in ('Privileged', 'CapAdd', 'Devices', 'DeviceCgroupRules')):
                raise RuntimeError('ordinary PostgreSQL unexpectedly requires extra host privileges or devices')
        deadline = time.monotonic() + 240
        while time.monotonic() < deadline:
            status = command('docker', 'inspect', '--format', '{{.State.Health.Status}}', self.application)
            # Application health proves the store and module owners, while the
            # embedder starts independently after the application. Index setup
            # requires its loaded model; the image health check verifies that.
            embedding = command('docker', 'inspect', '--format', '{{.State.Health.Status}}', self.embedder)
            if status == 'healthy' and embedding == 'healthy':
                return
            time.sleep(2)
        safe = lambda value: value if value in ('healthy', 'unhealthy', 'starting') else 'unknown'
        raise RuntimeError(f'{self.role} health timeout: application={safe(status)} embedder={safe(embedding)}')

    def kb_request(self, path, body=None, authenticated=True):
        code = '''import http.client,json,sys
a=json.load(sys.stdin); c=http.client.HTTPConnection('127.0.0.1',8741,timeout=70)
h={'Content-Type':'application/json'}
if a['token']: h['Authorization']='Bearer '+a['token']
c.request('GET' if a['body'] is None else 'POST',a['path'],None if a['body'] is None else (a['body'] if isinstance(a['body'],str) else json.dumps(a['body'])),h)
r=c.getresponse(); print(json.dumps([r.status,json.loads(r.read())]))
'''
        return json.loads(command('docker', 'exec', '-i', self.application, 'python3', '-c', code,
            data=json.dumps(dict(path=path, body=body,
                token=self.env['AIMEE_KB_API_BEARER_TOKEN'] if authenticated else ''))))


def application_metadata_is_private(stack):
    entries = json.loads(command('docker', 'inspect', '--format', '{{json .Config.Env}}', stack.application))
    names = [entry.partition('=')[0] for entry in entries]
    forbidden = {'AIMEE_STORE_URL', 'AIMEE_STORE_MIGRATION_URL', 'AIMEE_DB2_URL', 'AIMEE_KB_CONN'}
    return not any(name in forbidden or name.endswith(('_PASSWORD', '_API_KEY', '_TOKEN', '_PRIVATE_KEY')) for name in names)


def graph_intermediate_scope_gate(kb, check):
    """MR-01/A3: a visible endpoint cannot authorize a hidden bridge."""
    key = 'mr01-bridge-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    sql(f"""BEGIN;
      INSERT INTO memories(tier,kind,key,content,scope_type,scope_value) VALUES
        ('L2','fact','{key}-visible','visible graph evidence','project','{key}'),
        ('L2','fact','{key}-hidden','hidden graph evidence','project','{key}-private');
      INSERT INTO entity_edges(source,relation,target) VALUES
        ('{key}-root','calls','{key}-middle'),('{key}-middle','calls','{key}-target');
      INSERT INTO fact_evidence(assertion_id,source_kind,source_id,stance)
        SELECT e.id,'memory','memory:'||m.id::text,'supports' FROM entity_edges e JOIN memories m
        ON m.key=CASE WHEN e.source='{key}-root' THEN '{key}-hidden' ELSE '{key}-visible' END
        WHERE e.source IN ('{key}-root','{key}-middle');
      COMMIT""")
    def walk():
        return kb.kb_request('/v1/actions/memory.ontology', dict(
            action='walk', entity=key+'-root', hops=2, scope_context=True, project=key))
    def withheld(label):
        code, body = walk()
        wire = json.dumps(body)
        check(label, code == 200 and body.get('status') == 'ok' and body.get('entries') == []
              and key+'-middle' not in wire and key+'-target' not in wire)
    try:
        withheld('Graph HTTP hides the intermediate and target behind unauthorized evidence')
        sql(f"""UPDATE fact_evidence f SET source_id='memory:'||m.id::text FROM memories m,entity_edges e
          WHERE f.assertion_id=e.id AND e.source='{key}-root' AND m.key='{key}-visible'""")
        code, body = walk()
        check('Graph HTTP restores the authorized two-hop path', code == 200 and body.get('status') == 'ok'
              and len(body.get('entries', [])) == 2)
        sql(f"""UPDATE fact_evidence f SET source_id='memory:'||m.id::text FROM memories m,entity_edges e
          WHERE f.assertion_id=e.id AND e.source='{key}-root' AND m.key='{key}-hidden'""")
        withheld('Graph HTTP withholds the previously visible path after scope loss')
    finally:
        sql(f"""DELETE FROM entity_edges WHERE source IN ('{key}-root','{key}-middle');
          DELETE FROM memories WHERE key IN ('{key}-visible','{key}-hidden')""")


def legacy_query_eligibility_gate(kb, check):
    key = 'legacy-current-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    sql(f"""BEGIN;
      INSERT INTO memories(key,content,tier,kind,scope_type,scope_value,confidence,use_count)
        SELECT '{key}-'||name,'{key} current source','L2','fact','project','{key}',1,1000000
        FROM (VALUES('open'),('utc'),('offset')) x(name);
      UPDATE memories SET valid_from=to_char(CURRENT_TIMESTAMP AT TIME ZONE 'UTC','YYYY-MM-DD HH24:MI:SS.US') WHERE key='{key}-utc';
      UPDATE memories SET valid_from=CURRENT_TIMESTAMP::text WHERE key='{key}-offset';
      INSERT INTO memories(key,content,tier,kind,scope_type,scope_value,confidence,use_count,lifecycle_state,activation_suppressed,valid_from,valid_until)
        SELECT '{key}-'||name,'{key} unavailable source','L2','fact','project','{key}',1,1000000,state,suppressed,starts,ends
        FROM (VALUES
          ('future','active',0,(CURRENT_TIMESTAMP+interval '1 hour')::text,''),
          ('expired','active',0,'',CURRENT_TIMESTAMP::text),
          ('suppressed','active',1,'',''),('superseded','superseded',0,'',''),
          ('archived','archived',0,'',''),('retired','retired',1,'',''),
          ('quarantined','quarantined',0,'',''),('rejected','rejected',0,'',''),
          ('unknown','unknown',0,'',''),('deleted','deleted',0,'',''),('revoked','revoked',0,'','')) x(name,state,suppressed,starts,ends);
      INSERT INTO memories(key,content,tier,kind,scope_type,scope_value,confidence,use_count)
        VALUES('{key}-private','{key} hidden source','L2','fact','project','{key}-private',1,1000000);
      COMMIT""")
    try:
        expected = {key+'-open', key+'-utc', key+'-offset'}
        for verb, extra in [
            ('top_l2_facts', {}), ('list_session_scope_priority', {}),
            ('list_session_scope_priority_like', dict(pattern=key+'%')),
            ('search_facts_patterns_by_keyword', dict(keyword=key)),
            ('load_eval_corpus', {}),
        ]:
            code, result = kb.kb_request('/v1/actions/memory.'+verb,
                dict(scope_context=True, project=key, max=3, **extra))
            rows = result.get('memories', [])
            check('Legacy query current eligibility before limits: '+verb, code == 200 and
                  result.get('status') == 'ok' and len(rows) == 3 and {r.get('key') for r in rows} == expected)
        # History admits retained old versions, but not suppressed active,
        # erased, revoked, rejected, quarantined, unknown or cross-scope rows.
        sql(f"UPDATE memories SET key=replace(key,'{key}-','{key}#v') WHERE key LIKE '{key}-%'")
        expected_history = {key+'#v'+name for name in
                            ('open', 'utc', 'offset', 'future', 'expired', 'superseded', 'archived', 'retired')}
        for limit in (64, 3):
            code, result = kb.kb_request('/v1/actions/memory.fact_history',
                dict(key=key, scope_context=True, project=key, max=limit))
            rows = result.get('history', [])
            keys = {r.get('key') for r in rows}
            check('Historical eligibility and explicit scope before limit '+str(limit),
                  code == 200 and result.get('status') == 'ok' and
                  len(rows) == min(limit, len(expected_history)) and keys <= expected_history and
                  (limit < len(expected_history) or keys == expected_history))
        literal_key = key + '_%'
        sql(f"""INSERT INTO memories(key,content,tier,kind,scope_type,scope_value)
          VALUES('{literal_key}','literal current','L2','fact','project','{key}'),
                ('{literal_key}#v1','literal predecessor','L2','fact','project','{key}'),
                ('{key}_other#v1','unrelated predecessor','L2','fact','project','{key}')""")
        code, result = kb.kb_request('/v1/actions/memory.fact_history',
            dict(key=literal_key, scope_context=True, project=key, max=64))
        rows = result.get('history', [])
        check('History treats wildcard characters as literal identity', code == 200 and
              result.get('status') == 'ok' and len(rows) == 2 and
              {r.get('key') for r in rows} == {literal_key, literal_key+'#v1'})
    finally:
        sql(f"DELETE FROM memories WHERE key LIKE '{key}%'")


def preview_source_version_gate(kb, check):
    """Exact canonical and summary versions through the authenticated Go owner."""
    # Prevent the change-journal consumer from re-enqueuing fixture jobs. The
    # fixture also consumes its jobs atomically, so an already-running index
    # batch cannot pick them up after this barrier is acquired.
    with paused_relation_consumer(kb):
        _preview_source_version_gate(kb, check)


def _preview_source_version_gate(kb, check):
    key = 'preview-source-' + uuid.uuid4().hex
    summary_id = 9007199254740993 + uuid.uuid4().int % 1000000000
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    fixture = json.loads(sql(f"""BEGIN;
        INSERT INTO memories(tier,kind,key,content,scope_type,scope_value) VALUES
          ('L2','fact','{key}-headline','canonical content','project','{key}'),
          ('L2','fact','{key}-fallback','fallback content','project','{key}');
        INSERT INTO memory_summaries(id,memory_id,scope,summary)
          SELECT {summary_id},id,'headline','exact headline' FROM memories WHERE key='{key}-headline';
        UPDATE kb_async_jobs SET status='done' WHERE kind='memory_index' AND document_id IN
          (SELECT id FROM memories WHERE key IN ('{key}-headline','{key}-fallback'));
        SELECT json_build_object('owner_id',(SELECT owner_id::text FROM memory_collection_owner WHERE id=1),
          'parent_id',id::text,'parent_revision',record_revision::text) FROM memories WHERE key='{key}-headline';
        COMMIT"""))
    def observe_summary():
        # Fixture-only producer observation; public reads must never stamp this.
        sql(f"""UPDATE derived_memory_dependencies d SET input_version=m.record_revision::text,
          extractor_version='go-derived-text-v1',derivation_policy_version='summary-input-v1'
          FROM memories m WHERE d.derived_kind='summary' AND d.derived_memory_id='{summary_id}'
          AND d.input_kind='memory' AND d.input_id=m.id::text""")
    def previews():
        return kb.kb_request('/v1/actions/memory.diagnose_scoped',
                             dict(query=key, project=key, scope_context=True, format='ingress', limit=5))
    def revalidate(refs, project=key):
        return kb.kb_request('/v1/actions/memory.revalidate_sources',
            dict(scope_context=True, project=project, include_all=False,
                 revalidation=dict(schema_version=1, check_id=uuid.uuid4().hex, sources=refs)))
    def matches(result):
        p = result.get('memory_projection', {})
        rows = result.get('memories', [])
        rendered = ''.join(f"  - memory:{r['id']} {r['key']} [{r['tier']}/{r['kind']} score={r['score_text']} headline_missing={str(not bool(r['headline'])).lower()}]\n"
                           f"    > {r['headline'] or r['content']}\n" for r in rows)
        identity = dict(schema_version=1, projection_digest=p.get('projection_digest'), retained_items=p.get('retained_items'))
        digest = hashlib.sha256(json.dumps(identity, ensure_ascii=False, separators=(',', ':')).encode()).hexdigest()
        return p.get('projection_digest') == 'sha256:' + hashlib.sha256(rendered.encode()).hexdigest() and p.get('rendered_bytes') == len(rendered.encode()) and p.get('selection_digest') == 'sha256:' + digest
    try:
        code, unobserved = previews()
        unobserved_refs = unobserved.get('memory_projection', {}).get('retained_items', [])
        check('Preview withholds unobserved summary and retains canonical fallback', code == 200 and matches(unobserved) and
              len(unobserved_refs) == 2 and all(r.get('source_version', {}).get('record_kind') == 'memory_record' for r in unobserved_refs))
        observe_summary()
        code, before = previews()
        refs = before.get('memory_projection', {}).get('retained_items', [])
        summary = next((r.get('source_version', {}) for r in refs if r.get('stable_id') == str(summary_id)), {})
        check('Preview commits exact rendered bytes and selected source versions', code == 200 and len(refs) == 2 and matches(before))
        check('Preview preserves large summary ID and canonical parent revision', summary.get('record_kind') == 'memory_summary' and
              summary.get('version') == dict(schema_version=1, owner_id=fixture['owner_id'], record_id=str(summary_id), record_revision='1') and
              summary.get('memory_parents') == [dict(schema_version=1, owner_id=fixture['owner_id'], record_id=fixture['parent_id'], record_revision=fixture['parent_revision'])])
        check('Preview fallback binds its canonical source', any(r.get('source_version', {}).get('record_kind') == 'memory_record' for r in refs))
        code, result = revalidate(refs)
        check('Preview final source check accepts current sources', code == 200 and result.get('eligible') is True)
        code, result = revalidate(refs, key+'-hidden')
        check('Preview final source check refuses hidden sources', code == 200 and result.get('eligible') is False)
        sql(f"UPDATE memory_summaries SET summary=summary,record_revision=999 WHERE id={summary_id}")
        code, result = revalidate(refs)
        check('Preview no-op dependency reset requires producer observation', code == 200 and result.get('eligible') is False)
        observe_summary()
        code, result = revalidate(refs)
        check('Preview observed no-op preserves source revision', code == 200 and result.get('eligible') is True)
        sql(f"UPDATE memory_summaries SET summary='revised headline' WHERE id={summary_id}")
        code, result = revalidate(refs)
        check('Preview final source check refuses independently edited summary', code == 200 and result.get('eligible') is False)
        code, after = previews()
        fresh_refs = after.get('memory_projection', {}).get('retained_items', [])
        check('Preview edited summary cannot acquire freshness from a new read', code == 200 and matches(after) and
              len(fresh_refs) == 2 and all(r.get('source_version', {}).get('record_kind') == 'memory_record' for r in fresh_refs))
        observe_summary()
        code, after = previews()
        fresh_refs = after.get('memory_projection', {}).get('retained_items', [])
        fresh_summary = next((r.get('source_version', {}) for r in fresh_refs if r.get('stable_id') == str(summary_id)), {})
        check('Preview producer observation binds revised summary without inventing parent change', code == 200 and matches(after) and
              fresh_summary.get('version', {}).get('record_revision') == '2' and fresh_summary.get('memory_parents') == summary.get('memory_parents'))
        code, result = revalidate(fresh_refs)
        check('Preview final source check accepts refreshed summary', code == 200 and result.get('eligible') is True)
        # Atomically consume only fixture jobs: this gate exercises serving of
        # deliberately stale summaries, independently of asynchronous repair.
        sql(f"""BEGIN;
          UPDATE memories SET content='revised canonical parent' WHERE key='{key}-headline';
          UPDATE kb_async_jobs SET status='done' WHERE kind='memory_index' AND document_id IN
            (SELECT id FROM memories WHERE key='{key}-headline');
          COMMIT""")
        code, result = revalidate(fresh_refs)
        check('Preview parent edit invalidates previously observed summary', code == 200 and result.get('eligible') is False)
        code, after = previews()
        fresh_refs = after.get('memory_projection', {}).get('retained_items', [])
        check('Preview stale summary cannot borrow the new parent revision', code == 200 and matches(after) and
              len(fresh_refs) == 2 and all(r.get('source_version', {}).get('record_kind') == 'memory_record' for r in fresh_refs))
        code, result = revalidate(fresh_refs)
        check('Preview current canonical fallback passes after parent edit', code == 200 and result.get('eligible') is True)
        sql(f"""BEGIN;
          UPDATE memories SET content='revised fallback' WHERE key='{key}-fallback';
          UPDATE kb_async_jobs SET status='done' WHERE kind='memory_index' AND document_id IN
            (SELECT id FROM memories WHERE key='{key}-fallback');
          COMMIT""")
        code, result = revalidate(fresh_refs)
        check('Preview final source check refuses changed canonical fallback', code == 200 and result.get('eligible') is False)
    finally:
        sql(f"DELETE FROM memories WHERE key IN ('{key}-headline','{key}-fallback')")


@contextlib.contextmanager
def paused_relation_consumer(kb):
    # Keep deliberately stale negative fixtures from being repaired while their
    # HTTP read fences are measured. Other database requests remain available.
    proc = subprocess.Popen(['docker', 'exec', '-i', kb.postgres, 'psql', '-U', 'postgres',
                             '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1'],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, bufsize=1)
    try:
        proc.stdin.write("DO $$ BEGIN PERFORM pg_advisory_lock(741901620110046301::bigint); END $$; SELECT 'consumer-paused';\n")
        proc.stdin.flush()
        ready, _, _ = select.select([proc.stdout], [], [], 65)
        if not ready or proc.stdout.readline().strip() != 'consumer-paused':
            raise RuntimeError('relation consumer fixture barrier unavailable')
        yield
    finally:
        if proc.poll() is None:
            try:
                proc.communicate("SELECT pg_advisory_unlock(741901620110046301::bigint);\n\\q\n", timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()


def linked_relation_input_gate(kb, check):
    with paused_relation_consumer(kb):
        linked_relation_input_checks(kb, check)


def linked_relation_input_checks(kb, check):
    """Verify copied-input and link fences through authenticated graph endpoints."""
    key = 'linked-input-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    fixture = json.loads(sql(f"""BEGIN;
        INSERT INTO memories(tier,kind,key,content,scope_type,scope_value) VALUES
          ('L2','fact','{key}-parent','parent','project','{key}'),
          ('L2','fact','{key}-target','linked source','project','{key}');
        INSERT INTO memory_links(source_id,target_id,relation)
          SELECT p.id,t.id,'related_to' FROM memories p,memories t
          WHERE p.key='{key}-parent' AND t.key='{key}-target';
        INSERT INTO memory_entities(memory_id,entity)
          SELECT id,'{key}' FROM memories WHERE key='{key}-parent';
        INSERT INTO memory_relations(memory_id,src_entity,relation,dst_entity,fact_text)
          SELECT id,'{key}','related_to','linked-target','{key} copied linked source'
          FROM memories WHERE key='{key}-parent';
        INSERT INTO memory_lineage(object_type,object_id,source_kind,source_ref)
          SELECT 'relation',r.id,'memory-index-v1',r.memory_id::text FROM memory_relations r
          WHERE r.src_entity='{key}';
        INSERT INTO memory_lineage(object_type,object_id,source_kind,source_ref)
          SELECT 'relation',r.id,'memory-relation-input-v2',
            (jsonb_build_object('record_id',m.id::text,'record_revision',m.record_revision::text) ||
             CASE WHEN m.key='{key}-target' THEN jsonb_build_object('link_id',l.id::text) ELSE '{{}}'::jsonb END)::text
          FROM memory_relations r JOIN memory_links l ON l.source_id=r.memory_id
          JOIN memories m ON m.id IN(l.source_id,l.target_id) WHERE r.src_entity='{key}';
        UPDATE kb_async_jobs SET status='done' WHERE kind='memory_index' AND document_id IN
          (SELECT id FROM memories WHERE key IN ('{key}-parent','{key}-target'));
        SELECT json_build_object('relation_id',r.id,'target_id',l.target_id,'link_id',l.id)
          FROM memory_relations r JOIN memory_links l ON l.source_id=r.memory_id WHERE r.src_entity='{key}';
        COMMIT"""))
    def reads(label, expected):
        for verb, field in [('search_graph','relations'), ('entity_edges','edges'), ('entity_profile','profile')]:
            code, result = kb.kb_request('/v1/actions/memory.'+verb,
                dict(query=key+' copied linked source', entity=key, project=key, scope_context=True, limit=1))
            value = result.get(field, {} if field == 'profile' else [])
            count = value.get('relation_count', -1) if field == 'profile' else len(value)
            check('Linked input '+label+' on '+verb, code == 200 and count == expected)
    try:
        reads('is initially visible', 1)
        sql(f"UPDATE memories SET valid_until='2000-01-01' WHERE id={fixture['target_id']}")
        reads('expiry withholds copied text', 0)
        sql(f"UPDATE memories SET valid_until='' WHERE id={fixture['target_id']}")
        reads('restoration cannot reuse old observation', 0)
        sql(f"""UPDATE memory_lineage SET source_ref=jsonb_set(source_ref::jsonb,'{{record_revision}}',
            to_jsonb((SELECT record_revision::text FROM memories WHERE id={fixture['target_id']})))::text
            WHERE object_type='relation' AND object_id={fixture['relation_id']}
            AND source_kind='memory-relation-input-v2' AND source_ref::jsonb->>'record_id'='{fixture['target_id']}'""")
        reads('fresh observed input is visible', 1)
        sql(f"DELETE FROM memory_links WHERE id={fixture['link_id']}")
        reads('deleted link withholds copied relationship', 0)
    finally:
        sql(f"""DELETE FROM memory_lineage WHERE object_type='relation' AND object_id={fixture['relation_id']};
            DELETE FROM memories WHERE key IN ('{key}-parent','{key}-target')""")


def relation_consumer_rebuild_gate(kb, check):
    """Exercise the real Go background consumer and generator, without direct apply."""
    key = 'relation-rebuild-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    def copied(text):
        return sql(f"""SELECT count(*) FROM memory_relations r JOIN memories p ON p.id=r.memory_id
            WHERE p.key='{key}-parent' AND r.fact_text LIKE '%{text}%' AND EXISTS(
              SELECT 1 FROM memory_lineage d JOIN memories t ON t.key='{key}-target'
              WHERE d.object_type='relation' AND d.object_id=r.id
                AND d.source_kind='memory-relation-input-v2'
                AND d.source_ref::jsonb->>'record_id'=t.id::text
                AND d.source_ref::jsonb->>'record_revision'=t.record_revision::text)""").strip() == '1'
    def await_copy(text):
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            if copied(text):
                return True
            time.sleep(1)
        return False
    try:
        sql(f"""BEGIN;
          INSERT INTO memories(tier,kind,key,content,scope_type,scope_value) VALUES
            ('L2','fact','{key}-parent','parent','project','{key}'),
            ('L2','fact','{key}-target','original copied detail','project','{key}');
          INSERT INTO memory_links(source_id,target_id,relation)
            SELECT p.id,t.id,'related_to' FROM memories p,memories t
            WHERE p.key='{key}-parent' AND t.key='{key}-target'; COMMIT""")
        check('Background relation generator records current copied input', await_copy('original copied detail'))
        sql(f"UPDATE memories SET content='replacement copied detail' WHERE key='{key}-target'")
        check('Background invalidation rebuilds dependent from target mutation', await_copy('replacement copied detail'))
        # Pause application in SQL until the process is gone, then release it.
        # The committed mutation must remain pending across the worker restart.
        with paused_relation_consumer(kb):
            sql(f"UPDATE memories SET content='restart copied detail' WHERE key='{key}-target'")
            command('docker', 'restart', kb.application)
        kb.start()
        check('Background invalidation survives application restart', await_copy('restart copied detail'))
        sql(f"UPDATE memory_links SET relation='supports' WHERE source_id=(SELECT id FROM memories WHERE key='{key}-parent')")
        check('Link-only edit rebuilds the source relation', await_copy('supports restart copied detail'))
        sql(f"DELETE FROM memory_links WHERE source_id=(SELECT id FROM memories WHERE key='{key}-parent')")
        deadline = time.monotonic() + 60
        removed = False
        while time.monotonic() < deadline:
            removed = sql(f"""SELECT count(*) FROM memory_relations r JOIN memories p ON p.id=r.memory_id
                WHERE p.key='{key}-parent' AND r.dst_entity='{key}-target'""").strip() == '0'
            if removed:
                break
            time.sleep(1)
        check('Link deletion removes the materialized dependent relation', removed)
    finally:
        sql(f"""DELETE FROM memory_lineage WHERE object_type='relation' AND object_id IN
            (SELECT r.id FROM memory_relations r JOIN memories m ON m.id=r.memory_id WHERE m.key='{key}-parent');
            DELETE FROM memories WHERE key IN ('{key}-parent','{key}-target')""")


def future_index_admission_gate(kb, check):
    key = 'future-index-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    mid = int(sql(f"""INSERT INTO memories(tier,kind,key,content,scope_type,scope_value,valid_from)
        VALUES('L2','fact','{key}','I ride my bicycle to the office every morning.',
          'project','{key}',(clock_timestamp()+interval '45 seconds')::text) RETURNING id"""))
    parent = int(sql(f"""INSERT INTO memories(tier,kind,key,content,scope_type,scope_value)
        VALUES('L2','fact','{key}-parent','parent','project','{key}') RETURNING id"""))
    def linked_read():
        code, result = kb.kb_request('/v1/actions/memory.search_graph',
            dict(query=key, project=key, scope_context=True, limit=16))
        return code, [r for r in result.get('relations', []) if r.get('memory_id') == parent and r.get('dst_entity') == key]
    try:
        sql(f"INSERT INTO memory_links(source_id,target_id,relation) VALUES({parent},{mid},'related_to')")
        ready = False
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            ready = sql(f"""SELECT count(*) FROM memories m JOIN memory_embeddings e ON e.point_id=m.id
                WHERE m.id={mid} AND m.valid_from::timestamptz>clock_timestamp()
                AND EXISTS(SELECT 1 FROM kb_async_jobs j WHERE j.kind='memory_index' AND j.document_id=m.id AND j.status='done')
                AND EXISTS(SELECT 1 FROM kb_async_jobs j WHERE j.kind='memory_index' AND j.document_id={parent} AND j.status='done')
                AND EXISTS(SELECT 1 FROM memory_relations r WHERE r.memory_id={parent} AND r.dst_entity='{key}')
                AND EXISTS(SELECT 1 FROM memory_relation_consumer_positions c JOIN memory_collection_generations g
                  USING(scope_type,scope_value) WHERE c.scope_type='project' AND c.scope_value='{key}' AND c.generation=g.generation)""").strip() == '1'
            if ready:
                break
            time.sleep(1)
        check('Future-valid record is indexed before its serving boundary', ready)
        args = dict(id=mid, project=key, scope_context=True)
        code, before = kb.kb_request('/v1/actions/memory.get', args)
        check('Pre-indexing cannot grant an early current read', before.get('kind') == 'not_found')
        code, early_relations = linked_read()
        check('Prepared future linked input remains hidden before activation', code == 200 and not early_relations)
        relation_id = sql(f"SELECT id FROM memory_relations WHERE memory_id={parent} AND dst_entity='{key}'")
        version = sql(f"SELECT record_revision FROM memories WHERE id={mid}")
        indexed_at = sql(f"SELECT indexed_at FROM vector_index_ops WHERE point_id={mid}")
        deadline = time.monotonic() + 50
        after = {}
        while time.monotonic() < deadline:
            code, after = kb.kb_request('/v1/actions/memory.get', args)
            if after.get('status') == 'ok':
                break
            time.sleep(1)
        check('Clock-only validity activation exposes the prepared record',
              code == 200 and after.get('memory', {}).get('id') == mid)
        check('Activation needs neither another canonical write nor another embedding',
              sql(f"SELECT record_revision FROM memories WHERE id={mid}") == version and
              sql(f"SELECT indexed_at FROM vector_index_ops WHERE point_id={mid}") == indexed_at)
        code, live_relations = linked_read()
        check('Clock-only activation exposes the prepared copied relation',
              code == 200 and len(live_relations) == 1 and str(live_relations[0].get('id')) == relation_id)
    finally:
        sql(f"""DELETE FROM memory_lineage WHERE object_type='relation' AND object_id IN
            (SELECT id FROM memory_relations WHERE memory_id={parent});
            DELETE FROM memories WHERE id IN({mid},{parent})""")


@contextlib.contextmanager
def locked_episode_fixture_parent(kb, parent_id):
    # The real indexer takes FOR UPDATE on this parent before replacing its
    # generated episodes. Keep the deliberately synthetic producer row stable
    # while testing its read fence; ordinary SELECTs and FK checks still work.
    proc = subprocess.Popen(['docker', 'exec', '-i', kb.postgres, 'psql', '-U', 'postgres',
                             '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1'],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, bufsize=1)
    try:
        proc.stdin.write(f"BEGIN; SELECT id FROM memories WHERE id={int(parent_id)} FOR NO KEY UPDATE;\n")
        proc.stdin.flush()
        ready, _, _ = select.select([proc.stdout], [], [], 65)
        if not ready or proc.stdout.readline().strip() != str(parent_id):
            raise RuntimeError('episode fixture parent barrier unavailable')
        yield
    finally:
        if proc.poll() is None:
            try:
                proc.communicate("ROLLBACK;\n\\q\n", timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()


def activate_embedding_generation(kb, check, version):
    """Give each isolated KB a verified dense arm before evidence coverage."""
    # Coverage requires an available dense arm as well as the lexical hit.
    # Fresh installations have no active generation. Initialize it through
    # the real owner, including any exact fixture assertion revisions.
    # The ordinary fixture bearer remains service-scoped. Only the local
    # disposable instance owner may run cross-scope index maintenance.
    service_token = kb.env['AIMEE_KB_API_BEARER_TOKEN']
    def install_bearer(token):
        command('docker', 'exec', '-i', '-u', '1000',
                '-e', 'AIMEE_VAULT_ENV_OVERWRITE=1', kb.application,
                'aimee-kb', '--bootstrap-vault-stdin',
                data='AIMEE_KB_API_BEARER_TOKEN=' + token + '\0')
        command('docker', 'restart', kb.application)
        deadline = time.monotonic() + 120
        while command('docker', 'inspect', '--format', '{{.State.Health.Status}}', kb.application) != 'healthy':
            if time.monotonic() >= deadline:
                raise RuntimeError('typed fixture owner restart did not become healthy')
            time.sleep(1)
        kb.env['AIMEE_KB_API_BEARER_TOKEN'] = token
    try:
        install_bearer(secrets.token_hex(32))
        deadline = time.monotonic() + 180
        while True:
            code, indexed = kb.kb_request('/v1/actions/memory.reembed_start', dict(
                version=version, embedding_command=kb.env['EMBEDDER_URL'], scope='all'))
            # Retain only fixed diagnostic fields. Never export response text,
            # provider URLs, caller input or enrollment credentials.
            diagnostic = dict(http_status=code,
                status=indexed.get('status') if indexed.get('status') in ('ok', 'error') else 'other')
            for field in ('failed', 'embedded', 'total', 'done', 'last_id'):
                value = indexed.get(field)
                if type(value) is int and value >= 0:
                    diagnostic[field] = value
            for field in ('ready', 'more'):
                if type(indexed.get(field)) is bool:
                    diagnostic[field] = indexed[field]
            (kb.output / 'typed-index-state.json').write_text(json.dumps(diagnostic, indent=2) + '\n')
            indexing_ok = code == 200 and indexed.get('status') == 'ok' and not indexed.get('failed', 0)
            if not indexing_ok:
                # The same fixed fields as the evidence file, so the log says why.
                print('typed fixture indexing state: ' + json.dumps(diagnostic, sort_keys=True), flush=True)
            check('Typed fixture indexing succeeds', indexing_ok)
            if indexed.get('ready') is True:
                break
            if time.monotonic() >= deadline:
                raise RuntimeError('typed fixture indexing did not become ready')
            time.sleep(1)
        code, activated = kb.kb_request('/v1/actions/memory.reembed_cutover', dict(scope='all'))
        check('Typed fixture activates its verified embedding generation', code == 200 and
              activated.get('status') == 'ok')
    finally:
        install_bearer(service_token)


def typed_source_version_gate(kb, check):
    """Observe real assertion versions through the authenticated KB/Go path."""
    key = 'typed-version-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    fixture = json.loads(sql(f"""BEGIN;
        INSERT INTO fact_graph_commits(commit_id,operation,actor_principal,actor_role,authority_rank,status)
        VALUES('{key}','assert','test:typed-version','system',100,'open');
        INSERT INTO entity_edges(source,relation,target,edge_class,assertion_kind,lifecycle_state,
          confidence_class,confidence,authority_rank,commit_id)
        VALUES('{key}','naming_convention','fixture','semantic','world_fact','persistent','A',.9,80,'{key}');
        INSERT INTO fact_graph_changes(commit_id,assertion_id,action,existed_before,existed_after,
          after_lifecycle,after_confidence,after_authority_rank,after_version)
        SELECT '{key}',id,'assert',0,1,lifecycle_state,confidence,authority_rank,version
        FROM entity_edges WHERE commit_id='{key}';
        WITH parent AS (INSERT INTO memories(tier,kind,key,content,scope_type,scope_value)
          VALUES('L2','fact','{key}-parent','supporting source','project','{key}') RETURNING id)
        INSERT INTO fact_evidence(assertion_id,source_kind,source_id,stance)
          SELECT e.id,'memory','memory:'||p.id::text,'supports' FROM entity_edges e,parent p WHERE e.commit_id='{key}';
        SELECT json_build_object('owner_id',(SELECT owner_id::text FROM memory_collection_owner WHERE id=1),
          'record_id',id::text,'record_revision',version::text,
          'parent_id',(SELECT id::text FROM memories WHERE key='{key}-parent'),
          'parent_revision',(SELECT record_revision::text FROM memories WHERE key='{key}-parent'))
          FROM entity_edges WHERE commit_id='{key}';
        COMMIT"""))
    payload = dict(query=key, project=key, scope_context=True,
                   enable_observations=False, enable_approved_procedures=False)
    def call(extra=None):
        return kb.kb_request('/v1/actions/memory.assemble_typed_context', dict(payload, **(extra or {})))
    def selected(result):
        return next((r for r in result.get('retained_items', []) if r['stable_id'] == fixture['record_id']), {})
    def selected_text(result):
        return next((r.get('rendered') for r in result.get('channels', {}).get('current_assertions', {}).get('items', [])
                     if r.get('stable_id') == fixture['record_id']), None)
    def revalidate(ref, project=key, authenticated=True):
        request = dict(scope_context=True, project=project, include_all=False,
                       revalidation=dict(schema_version=1, check_id=uuid.uuid4().hex, sources=[ref]))
        return kb.kb_request('/v1/actions/memory.revalidate_sources', request, authenticated=authenticated)
    def matches(result):
        identity = dict(schema_version=1, projection_digest=result.get('projection_digest'),
                        retained_items=result.get('retained_items'))
        raw = json.dumps(identity, ensure_ascii=False, separators=(',', ':')).encode()
        return result.get('selection_digest') == 'sha256:' + hashlib.sha256(raw).hexdigest()
    try:
        activate_embedding_generation(kb, check, key)
        code, before = call()
        source = selected(before).get('source_version', {})
        expected = dict(schema_version=1, **{k:fixture[k] for k in ('owner_id','record_id','record_revision')})
        check('Typed assertion binds the exact owner record revision', code == 200 and
              source.get('record_kind') == 'semantic_assertion' and source.get('version') == expected and
              before.get('source_version_state') == 'record_versions_observed')
        check('Typed selection digest includes source revision evidence', matches(before))
        expected_parent = dict(schema_version=1, owner_id=fixture['owner_id'],
                               record_id=fixture['parent_id'], record_revision=fixture['parent_revision'])
        check('Typed assertion binds its direct memory parent revision',
              source.get('memory_parents') == [expected_parent] and source.get('memory_parent_state') == 'observed')
        requirements = dict(schema_version=1, task_revision='deployment-fixture:1', query_mode='current_state',
                            obligations=[dict(subject=key, relation='naming_convention')])
        code, covered = call(dict(evidence_requirements=requirements))
        coverage = covered.get('evidence_coverage', {})
        roles = coverage.get('roles', [])
        check('Typed coverage evaluates explicit current-state roles over retained evidence', code == 200 and
              coverage.get('status') == 'complete' and len(roles) == 1 and
              roles[0].get('retained_ids') == [fixture['record_id']] and
              coverage.get('selection_digest') == covered.get('selection_digest') and
              coverage.get('release_state') == 'not_revalidated')
        code, dropped = call(dict(evidence_requirements=requirements,
                                  context_limits=dict(schema_version=1, max_context_bytes=0)))
        roles = dropped.get('evidence_coverage', {}).get('roles', [])
        check('Typed coverage marks a packed-away role budget_dropped', code == 200 and
              dropped.get('context_sufficiency') == 'insufficient' and len(roles) == 1 and
              roles[0].get('status') == 'budget_dropped' and roles[0].get('retained_ids') == [])
        unrelated = dict(requirements, obligations=[dict(subject=key+'-unrelated', relation='naming_convention')])
        code, absent = call(dict(evidence_requirements=unrelated))
        check('Unrelated retrieved evidence cannot fill a current-state obligation', code == 200 and
              absent.get('context_sufficiency') == 'insufficient')
        recovery_budget = dict(max_rounds=1, max_new_items=1, max_tokens=256,
                               max_elapsed_ms=200, max_cost_microunits=0)
        code, proposed = call(dict(evidence_requirements=dict(unrelated, recovery_budget=recovery_budget)))
        plan = proposed.get('evidence_recovery', {})
        check('Missing role recovery remains a bounded host-admitted proposal', code == 200 and
              proposed.get('context_sufficiency') == 'insufficient' and
              plan.get('authority') == 'proposal_only' and plan.get('state') == 'awaiting_host_admission' and
              plan.get('proposed_budget') == recovery_budget and len(plan.get('actions', [])) == 1 and
              plan.get('selection_digest') == proposed.get('selection_digest'))
        code, blocked = call(dict(evidence_requirements=dict(requirements, recovery_budget=recovery_budget),
                                  context_limits=dict(schema_version=1, max_context_bytes=0)))
        plan = blocked.get('evidence_recovery', {})
        check('Recovery cannot retry evidence removed by packing', code == 200 and
              plan.get('state') == 'blocked' and plan.get('actions') == [] and
              any(gap.get('reason') == 'packing_budget_requires_host_revision' for gap in plan.get('remaining_gaps', [])))
        comparison = dict(requirements, query_mode='comparison', obligations=[
            *requirements['obligations'], dict(subject=key+'-other-side', relation='naming_convention')])
        code, compared = call(dict(evidence_requirements=comparison))
        check('MR-05 one retained side cannot complete a comparison', code == 200 and
              compared.get('context_sufficiency') == 'partial' and
              [role.get('status') for role in compared.get('evidence_coverage', {}).get('roles', [])] == ['satisfied', 'missing'])
        code, temporal = call(dict(evidence_requirements=dict(requirements, query_mode='temporal_change')))
        check('MR-05 current evidence cannot invent a predecessor or change date', code == 200 and
              temporal.get('context_sufficiency') == 'partial' and
              len(temporal.get('evidence_coverage', {}).get('roles', [])) == 3)
        grouped = dict(requirements, obligations=[dict(subject=key, relation='naming_convention', role='source_group')])
        code, grouped_result = call(dict(evidence_requirements=grouped))
        check('MR-05 source group uses scoped canonical origin lineage', code == 200 and
              grouped_result.get('context_sufficiency') == 'complete')
        independent = dict(requirements, obligations=[dict(subject=key, relation='naming_convention',
                                                          role='independent_support', min_independent=2)])
        code, uncertified = call(dict(evidence_requirements=independent))
        check('MR-05 uncertified origins cannot satisfy independent support', code == 200 and
              uncertified.get('context_sufficiency') == 'unknown')
        execution_requirements = dict(unrelated, task_revision=key+'-recovery:1',
                                      recovery_budget=dict(recovery_budget, max_elapsed_ms=2000))
        code, unadmitted = call(dict(evidence_requirements=execution_requirements, execute_recovery=True))
        check('MR-05 a service bearer alone cannot admit recovery work', code == 200 and unadmitted.get('status') == 'error' and
              unadmitted.get('kind') == 'recovery_not_admitted' and
              not unadmitted.get('evidence_recovery', {}).get('execution'))
        code, unknown = call(dict(evidence_requirements=dict(requirements, query_mode='timeline')))
        check('Unsupported evidence query mode remains unknown', code == 200 and unknown.get('context_sufficiency') == 'unknown')
        code, hidden_coverage = call(dict(evidence_requirements=requirements, project=key+'-hidden'))
        check('Hidden assertion cannot establish evidence coverage', code == 200 and
              hidden_coverage.get('context_sufficiency') != 'complete' and
              all(not role.get('retained_ids') for role in hidden_coverage.get('evidence_coverage', {}).get('roles', [])))
        code, again = call()
        # Other visible candidates and their retrieval traces can change while
        # background indexing progresses. This check concerns the exact fixture
        # source; whole-projection stability requires identical whole inputs.
        check('Unchanged typed assertion retains its source binding', code == 200 and
              selected(again) == selected(before) and matches(again))
        code, verified = revalidate(selected(before))
        check('Final source check accepts unchanged assertion and parent', code == 200 and
              verified.get('status') == 'ok' and verified.get('eligible') is True)
        code, hidden = revalidate(selected(before), project=key+'-hidden')
        check('Final source check refuses a newly hidden parent', code == 200 and hidden.get('eligible') is False)
        code, anonymous = revalidate(selected(before), authenticated=False)
        check('Final source check requires authenticated transport', code in (401, 403) and anonymous.get('eligible') is not True)
        sql(f"UPDATE memories SET content='changed supporting source' WHERE id={int(fixture['parent_id'])}")
        code, parent_changed = call()
        expected_parent['record_revision'] = str(int(fixture['parent_revision'])+1)
        check('Changed memory parent invalidates binding with identical assertion bytes', code == 200 and
              selected(parent_changed).get('source_version', {}).get('memory_parents') == [expected_parent] and
              selected_text(before) is not None and selected_text(parent_changed) == selected_text(before) and
              parent_changed.get('selection_digest') != before.get('selection_digest') and matches(parent_changed))
        code, stale = revalidate(selected(before))
        check('Final source check refuses parent changed after selection', code == 200 and stale.get('eligible') is False)
        code, current = revalidate(selected(parent_changed))
        check('Final source check accepts refreshed parent binding', code == 200 and current.get('eligible') is True)
        mid = int(fixture['record_id'])
        sql(f"""BEGIN; UPDATE entity_edges SET version=version+1 WHERE id={mid};
            INSERT INTO fact_graph_changes(commit_id,assertion_id,action,existed_before,existed_after,
              before_version,after_version,after_lifecycle,after_confidence,after_authority_rank)
            SELECT '{key}',id,'revise',1,1,version-1,version,lifecycle_state,confidence,authority_rank
            FROM entity_edges WHERE id={mid}; COMMIT""")
        code, changed = call()
        new_source = selected(changed).get('source_version', {}).get('version', {})
        check('Changed assertion revision cannot reuse the prior selection binding', code == 200 and
              new_source.get('record_revision') == str(int(fixture['record_revision'])+1) and
              new_source.get('owner_id') == fixture['owner_id'] and matches(changed) and
              changed.get('selection_digest') != before.get('selection_digest'))
        code, empty = call(dict(context_limits=dict(schema_version=1, max_context_bytes=0)))
        check('Omitted typed assertion claims no retained source revision', code == 200 and
              empty.get('retained_items') == [] and empty.get('source_version_state') == 'unavailable')
        # The legacy plain-text channel keeps the same wording, but now carries
        # source versions alongside it for assembly and later release decisions.
        def plain_facts():
            return kb.kb_request('/v1/actions/memory.facts', dict(query=key, project=key, scope_context=True))
        code, facts = plain_facts()
        fact_projection = facts.get('fact_projection', {})
        fact_source = selected(fact_projection).get('source_version', {})
        check('Plain facts bind exact assertion and parent revisions', code == 200 and
              fact_source.get('record_kind') == 'semantic_assertion' and
              fact_source.get('version') == new_source and fact_source.get('memory_parents') == [expected_parent])
        check('Plain facts digest binds rendered bytes and source selection', matches(fact_projection) and
              fact_projection.get('projection_digest') == 'sha256:' + hashlib.sha256(facts.get('facts', '').encode()).hexdigest() and
              fact_projection.get('rendered_bytes') == len(facts.get('facts', '').encode()))
        code, facts_again = plain_facts()
        check('Unchanged plain facts preserve selection identity', code == 200 and
              facts_again.get('fact_projection') == fact_projection)
        sql(f"UPDATE memories SET content='plain fact supporting source changed' WHERE id={int(fixture['parent_id'])}")
        code, facts_parent_changed = plain_facts()
        expected_parent['record_revision'] = str(int(expected_parent['record_revision'])+1)
        changed_facts_projection = facts_parent_changed.get('fact_projection', {})
        check('Parent revision changes plain fact binding with identical text', code == 200 and
              facts_parent_changed.get('facts') == facts.get('facts') and
              selected(changed_facts_projection).get('source_version', {}).get('memory_parents') == [expected_parent] and
              changed_facts_projection.get('selection_digest') != fact_projection.get('selection_digest') and matches(changed_facts_projection))
        # This authored episode has a different key from the parent, so indexing
        # cannot replace it with the generated parent-key episode.
        episode_id = sql(f"""INSERT INTO memory_episodes(memory_id,episode_key,episode_text,source_session)
            VALUES({int(fixture['parent_id'])},'{key}-episode','{key} episode','fixture') RETURNING id::text""").strip()
        payload.update(query=key+'-episode', enable_semantic_assertions=False, enable_episodes=True)
        def episode_source(result):
            return next((r.get('source_version', {}) for r in result.get('retained_items', [])
                         if r.get('channel') == 'episodes' and r.get('stable_id') == episode_id), {})
        code, episode = call()
        expected_episode = dict(schema_version=1, owner_id=fixture['owner_id'],
                                record_id=episode_id, record_revision='1')
        check('Typed episode binds its own and parent revisions', code == 200 and
              episode_source(episode) == dict(record_kind='memory_episode', version=expected_episode,
                  memory_parents=[expected_parent], memory_parent_state='observed') and matches(episode))
        sql(f"UPDATE memory_episodes SET episode_text=episode_text,record_revision=900 WHERE id={int(episode_id)}")
        code, episode_noop = call()
        check('Typed episode no-op preserves revision and selection', code == 200 and
              episode_noop.get('selection_digest') == episode.get('selection_digest'))
        sql(f"UPDATE memory_episodes SET source_session='edited provenance' WHERE id={int(episode_id)}")
        code, episode_edit = call()
        expected_episode['record_revision'] = '2'
        check('Episode provenance changes independently of its parent', code == 200 and
              episode_source(episode_edit).get('version') == expected_episode and
              episode_source(episode_edit).get('memory_parents') == [expected_parent] and
              episode_edit.get('selection_digest') != episode.get('selection_digest') and matches(episode_edit))
        sql(f"UPDATE memories SET content='episode supporting source changed' WHERE id={int(fixture['parent_id'])}")
        code, episode_parent_edit = call()
        expected_parent['record_revision'] = str(int(expected_parent['record_revision'])+1)
        check('Parent revision binds identical rendered episode bytes', code == 200 and
              episode_source(episode_parent_edit).get('version') == expected_episode and
              episode_source(episode_parent_edit).get('memory_parents') == [expected_parent] and
              episode_parent_edit.get('rendered_context') == episode_edit.get('rendered_context') and
              episode_parent_edit.get('selection_digest') != episode_edit.get('selection_digest') and matches(episode_parent_edit))
        code, episode_empty = call(dict(context_limits=dict(schema_version=1, max_context_bytes=0)))
        check('Omitted typed episode claims no retained source revision', code == 200 and
              episode_empty.get('retained_items') == [] and episode_empty.get('source_version_state') == 'unavailable')
        # Model an existing generator-owned row before/after its producer records
        # inputs. A serving read must never perform this observation itself.
        with locked_episode_fixture_parent(kb, fixture['parent_id']):
            sql(f"INSERT INTO memory_lineage(object_type,object_id,source_kind,source_ref) VALUES('episode',{int(episode_id)},'memory-index-v1','{fixture['parent_id']}')")
            code, unobserved = call()
            check('Generated episode without producer observations is withheld', code == 200 and not episode_source(unobserved))
            sql(f"""INSERT INTO memory_lineage(object_type,object_id,source_kind,source_ref)
              SELECT 'episode',e.id,'memory-episode-input-v1',jsonb_build_object(
                'record_id',m.id::text,'record_revision',m.record_revision::text,
                'episode_revision',e.record_revision::text,'summary_id','0','summary_revision','0')::text
              FROM memory_episodes e JOIN memories m ON m.id=e.memory_id WHERE e.id={int(episode_id)}""")
            code, observed = call()
            check('Generated episode with exact observed inputs is served', code == 200 and
                  episode_source(observed).get('version') == expected_episode and matches(observed))
            observed_refs = observed.get('retained_items', [])
        sql(f"UPDATE memories SET content='newer source must not certify old episode' WHERE id={int(fixture['parent_id'])}")
        code, stale = call()
        check('Generated episode cannot borrow a new parent revision', code == 200 and not episode_source(stale))
        code, refused = kb.kb_request('/v1/actions/memory.revalidate_sources',
            dict(scope_context=True, project=key, include_all=False,
                 revalidation=dict(schema_version=1, check_id=uuid.uuid4().hex, sources=observed_refs)))
        check('Previously retained generated episode fails release after parent edit', code == 200 and refused.get('eligible') is False)
    finally:
        # Canonical/index workers lock a memory before enqueueing its assertion.
        # Cleanup must use the same order before it owns the assertion job row.
        sql(f"""BEGIN; SELECT id FROM memories WHERE key='{key}-parent' FOR UPDATE;
            UPDATE entity_edges SET lifecycle_state='invalidated',version=version+1 WHERE commit_id='{key}';
            INSERT INTO fact_graph_changes(commit_id,assertion_id,action,existed_before,existed_after,
              before_version,after_version,after_lifecycle,after_confidence,after_authority_rank)
            SELECT '{key}',id,'retire',1,1,version-1,version,lifecycle_state,confidence,authority_rank
            FROM entity_edges WHERE commit_id='{key}';
            UPDATE memories SET lifecycle_state='retired' WHERE key='{key}-parent'; COMMIT""")


def typed_context_budget_gate(kb, check):
    """Exact projection bytes through the authenticated KB action and Go owner."""
    payload = dict(query='typed-budget-fixture', project='typed-budget-' + uuid.uuid4().hex,
        scope_context=True, enable_semantic_assertions=False, enable_observations=False,
        enable_approved_procedures=False, enable_working_context=True,
        recent_turns=['small constraint LIMIT_7', '界"\\\n' * 80])
    def call(limits=None):
        body = dict(payload)
        if limits is not None:
            body['context_limits'] = limits
        return kb.kb_request('/v1/actions/memory.assemble_typed_context', body)
    code, baseline = call()
    check('Typed projection retains both untrusted caller turns', code == 200 and
          baseline.get('status') == 'ok' and len(baseline.get('retained_items', [])) == 2)
    def selection_matches(result):
        identity = dict(schema_version=1, projection_digest=result.get('projection_digest'),
                        retained_items=result.get('retained_items'))
        encoded = json.dumps(identity, ensure_ascii=False, separators=(',', ':')).encode()
        return result.get('selection_digest') == 'sha256:' + hashlib.sha256(encoded).hexdigest()
    check('Typed projection identity binds rendered bytes and retained IDs', selection_matches(baseline))
    exact = len(baseline['rendered_context'].encode())
    for limit in (0, 1, 400, exact - 1, exact):
        code, result = call(dict(schema_version=1, max_context_bytes=limit))
        rendered = result.get('rendered_context', '').encode()
        a = result.get('context_accounting', {})
        check('Typed projection obeys byte limit ' + str(limit), code == 200 and
              result.get('status') == 'ok' and len(rendered) <= limit and
              a.get('max_context_bytes') == limit and a.get('rendered_bytes') == len(rendered))
        check('Typed projection binds exact accounting at limit ' + str(limit),
              a.get('boundary') == 'typed_memory_projection' and a.get('count_state') == 'exact' and
              a.get('unit') == 'utf8_bytes' and a.get('token_count_state') == 'unavailable' and
              a.get('digest') == 'sha256:' + hashlib.sha256(rendered).hexdigest())
        check('Typed projection binds retained IDs at limit ' + str(limit), selection_matches(result))
        if limit == 0:
            check('Zero byte typed projection emits no wrappers or retained IDs',
                  rendered == b'' and result.get('retained_items') == [] and
                  result.get('context_sufficiency') == 'insufficient')
        if limit == 400:
            partial_projection = result
            check('Typed byte packing preserves the earlier small item',
                  [r['stable_id'] for r in result['retained_items']] == ['turn:0'] and
                  b'LIMIT_7' in rendered)
        if limit == exact:
            check('Typed projection retains exact-fit serialized bytes',
                  result['rendered_context'] == baseline['rendered_context'])
    for field in ('max_context_tokens', 'max_request_tokens', 'reserved_response_tokens', 'reserved_tool_tokens'):
        code, result = call(dict(schema_version=1, **{field:0}))
        check('Typed projection refuses unavailable ' + field,
              code == 200 and result.get('kind') == 'unsupported_mode')

    malformed = {
        'null limits': 'null',
        'null byte cap': '{"schema_version":1,"max_context_bytes":null}',
        'null token cap': '{"schema_version":1,"max_context_tokens":null}',
        'duplicate byte cap': '{"schema_version":1,"max_context_bytes":0,"max_context_bytes":700}',
        'escaped duplicate cap': r'{"schema_version":1,"max_context_bytes":0,"max_context_byt\u0065s":700}',
        'case alias': '{"schema_version":1,"MAX_CONTEXT_BYTES":0}',
    }
    for name, limits in malformed.items():
        # Raw JSON preserves duplicates across the actual native HTTP adapter.
        raw = json.dumps(payload)[:-1] + ',"context_limits":' + limits + '}'
        code, result = kb.kb_request('/v1/actions/memory.assemble_typed_context', raw)
        check('Typed projection rejects ' + name + ' without serving context',
              (code >= 400 or result.get('status') == 'error') and
              not result.get('rendered_context') and not result.get('retained_items'))
    code, after = call()
    check('Typed projection remains usable after malformed limit refusals',
          code == 200 and after.get('status') == 'ok' and
          after.get('rendered_context') == baseline['rendered_context'] and
          after.get('selection_digest') == baseline['selection_digest'])


    # The native C-host/Go test covers actual integrity-gated emission. Here the
    # real authenticated writer/reader persists the projection-reference contract.
    turn = 'typed-evidence-' + uuid.uuid4().hex
    def refs_for(projection):
        return [dict(type='memory_projection_item',
                     ref='typed:v1:' + projection['selection_digest'] + ':' + r['channel'] + ':' + r['stable_id'])
                for r in projection['retained_items']]
    def merge(turn_id, refs):
        return kb.kb_request('/v1/actions/evidence.merge_retrieval_event',
                            dict(turn_id=turn_id, role='Recall', query_fingerprint='typed-fixture', surfaced_refs=refs))
    def trace(turn_id):
        return kb.kb_request('/v1/actions/evidence.trace_retrieval_event', dict(turn_id=turn_id))
    refs = refs_for(baseline)
    code, first = merge(turn, refs)
    check('Typed assembly references commit through authenticated evidence writer',
          code == 200 and first.get('status') == 'ok' and bool(first.get('retrieval_event_id')))
    code, found = trace(turn)
    check('Typed evidence preserves exact references without invented source versions',
          code == 200 and found.get('trace_status') == 'ok' and found.get('event', {}).get('surfaced_refs') == refs)
    code, again = merge(turn, refs)
    check('Repeated typed evidence merge preserves event identity', code == 200 and
          again.get('retrieval_event_id') == first['retrieval_event_id'])
    code, found = trace(turn)
    check('Repeated typed evidence merge does not duplicate references',
          code == 200 and found.get('event', {}).get('surfaced_refs') == refs)
    partial_refs = refs_for(partial_projection)
    code, changed = merge(turn, partial_refs)
    check('Repacked typed selection joins the same turn event', code == 200 and
          changed.get('retrieval_event_id') == first['retrieval_event_id'])
    code, found = trace(turn)
    check('Distinct accepted projection identities remain distinguishable', code == 200 and
          found.get('event', {}).get('surfaced_refs') == refs + partial_refs)
    code, empty = merge(turn + '-empty', [])
    check('Empty typed evidence does not create a bare event', code == 200 and
          empty.get('status') == 'ok' and empty.get('retrieval_event_id') == '')
    code, found = trace(turn + '-empty')
    check('Empty typed evidence trace remains explicitly unavailable',
          code == 200 and found.get('trace_status') == 'evidence_unavailable')
    large_refs = [dict(type='memory_projection_item', ref=refs[0]['ref'] + ':fixture:' + str(i)) for i in range(100)]
    code, large = merge(turn + '-large', large_refs)
    check('Large typed evidence writer accepts the reference batch', code == 200 and
          large.get('status') == 'ok' and bool(large.get('retrieval_event_id')))
    code, found = trace(turn + '-large')
    check('Bounded trace refuses a truncated event instead of reporting success', code == 200 and
          found.get('trace_status') == 'evidence_unavailable' and 'event' not in found and 'event_raw' not in found)
    code, replay = merge(turn + '-large', large_refs)
    check('Bounded-read refusal preserves subsequent event merge retries', code == 200 and
          replay.get('retrieval_event_id') == large['retrieval_event_id'])


def evidence_exact_identity_gate(kb, check):
    """Exact identity through authenticated evidence writers and public readers."""
    turn = 'exact-evidence-' + uuid.uuid4().hex
    expected = [42, '9007199254740992', '9007199254740993', '9223372036854775807']
    def action(name, payload):
        return kb.kb_request('/v1/actions/' + name, payload)
    code, written = action('evidence.emit_retrieval_event',
        dict(turn_id=turn, role='Recall', surfaced_ids=expected))
    check('Evidence writer accepts exact int64 source identities',
          code == 200 and written.get('status') == 'ok' and bool(written.get('retrieval_event_id')))
    code, trace = action('evidence.trace_retrieval_event', dict(turn_id=turn))
    event = trace.get('event', {})
    check('Evidence trace preserves adjacent large IDs and int64 maximum', code == 200 and
          event.get('surfaced_ids') == expected and
          [r.get('id') for r in event.get('surfaced_refs', [])] == expected and
          [r.get('id') for r in event.get('surfaced_items', [])] == expected)
    code, provenance = action('evidence.provenance_retrieval_event', dict(turn_id=turn))
    check('Evidence provenance retains exact source identity on lookup', code == 200 and
          [r.get('id') for r in provenance.get('sources', [])] == expected)
    code, outcome = action('memory.record_retrieval_outcome', dict(
        retrieval_event_id=written['retrieval_event_id'], rows=[
            dict(id=value, verdict='accepted', weight=0.8) for value in expected]))
    check('Memory outcome writer accepts exact source IDs', code == 200 and outcome.get('written') == 4)
    code, outcome = action('memory.record_retrieval_outcome', dict(
        retrieval_event_id=written['retrieval_event_id'], surfaced_row_id='9223372036854775807', verdict='accepted'))
    check('Single memory outcome accepts int64 maximum', code == 200 and outcome.get('written') == 1)
    invalid = [9007199254740992, 9007199254740993, 1.5, '9223372036854775808',
               '01', '9007199254740993\x00suffix']
    for i, value in enumerate(invalid):
        failed_turn = turn + '-invalid-' + str(i)
        code, result = action('evidence.emit_retrieval_event',
            dict(turn_id=failed_turn, role='Recall', surfaced_ids=[42, value]))
        check('Evidence rejects ambiguous or malformed ID case ' + str(i), result.get('status') == 'error')
        code, result = action('evidence.trace_retrieval_event', dict(turn_id=failed_turn))
        check('Invalid identity creates no partial event case ' + str(i), code == 200 and
              result.get('trace_status') == 'evidence_unavailable')
    code, outcome = action('memory.record_retrieval_outcome', dict(
        retrieval_event_id=written['retrieval_event_id'], surfaced_row_id=9007199254740993, verdict='accepted'))
    check('Outcome writer never attributes a rounded numeric ID', code == 200 and outcome.get('written') == 0)


def lineage_release_gate(kb, check):
    """MR-04: shipped HTTP evidence, transitive release and restore intent."""
    scope = 'mr04-lineage-' + uuid.uuid4().hex
    def sql(query):
        return command('docker', 'exec', kb.postgres, 'psql', '-U', 'postgres',
                       '-d', 'aimee_store', '-X', '-qAt', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate', '-c', query)
    def evidence(identity):
        code, body = kb.kb_request('/v1/actions/memory.evidence', dict(id=str(identity), project=scope, scope_context=True))
        check('MR-04 evidence reaches the shipping scoped owner', code == 200 and body.get('schema_version') == 1)
        return body
    code, root = kb.kb_request('/v1/actions/memory.store', dict(key=scope+'-root', content='MR04 retained origin', project=scope, scope_context=True))
    check('MR-04 creates a host-observed origin', code == 200 and root.get('status') == 'ok' and bool(root.get('id')))
    root_id = int(root['id'])
    try:
        original = evidence(root_id)
        check('MR-04 origin identity does not claim verified independence', original.get('source_family_count') == 1 and original.get('independent_support_count') is None)
        ids = json.loads(sql(f"""WITH inserted AS (
          INSERT INTO memories(key,content,scope_type,scope_value)
          SELECT '{scope}-copy-'||n,'MR04 copied claim','project','{scope}' FROM generate_series(1,30)n RETURNING id
        ) SELECT json_agg(id::text) FROM inserted"""))
        sql(f"""INSERT INTO memory_lineage(object_type,object_id,source_kind,source_ref)
          SELECT 'memory',child.id,'memory-cognify-input-v1',jsonb_build_object('schema_version',1,
          'owner_id',o.owner_id::text,'record_id',parent.id::text,'record_revision',parent.record_revision::text,
          'derived_revision',child.record_revision::text)::text
          FROM memories child,memories parent,memory_collection_owner o
          WHERE child.scope_value='{scope}' AND child.id<>{root_id} AND parent.id={root_id} AND o.id=1""")
        copies = [evidence(identity) for identity in ids]
        check('MR-04 thirty copies retain one origin without adding an independent vote', all(
            item.get('source_family_count') == 1 and item.get('origin_families') == original.get('origin_families') and
            item.get('independent_support_count') is None for item in copies))
        sql(f"UPDATE memories SET scope_value='{scope}-hidden' WHERE id={root_id}")
        hidden = evidence(ids[0])
        check('MR-04 hidden ancestor withholds identities and counts', hidden.get('lineage_state') == 'partial' and
              hidden.get('source_family_count') is None and hidden.get('evidence') == [] and hidden.get('origin_families') == [])
        sql(f"""BEGIN;SELECT set_config('aimee.memory_explicit_erasure','1',true);
          DELETE FROM memories WHERE id={root_id};COMMIT""")
        missing = evidence(ids[0])
        check('MR-04 hidden and missing ancestors have the same public diagnostic', hidden == missing)
        restored = subprocess.run(['docker','exec',kb.postgres,'psql','-U','postgres','-d','aimee_store','-X','-qAt','-v','ON_ERROR_STOP=1','-c',
            f"INSERT INTO memories(id,key,content,scope_type,scope_value) VALUES({root_id},'{scope}-restore','MR04 retained origin','project','{scope}-hidden')"],
            stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        check('MR-04 surviving intent rejects old content restoration', restored.returncode != 0 and 'surviving erasure intent' in restored.stderr)
        code, current = kb.kb_request('/v1/actions/memory.get',dict(id=str(ids[0]),project=scope,scope_context=True))
        check('MR-04 missing required input suppresses current derivative release', code == 200 and current.get('memory') is None)
    finally:
        sql(f"DELETE FROM memories WHERE scope_value IN ('{scope}','{scope}-hidden')")


def safe_correction_summary(proposed, unchanged):
    proposal = proposed.get('proposal')
    proposal = proposal if isinstance(proposal, dict) else {}
    kinds = ('review_required', 'forbidden', 'conflict', 'invalid_argument', 'unavailable', 'not_found')
    reasons = ('idempotency_conflict', 'expected_version_conflict', 'idempotent_result_unavailable',
               'instruction_override')
    messages = {'idempotent mutations require an authenticated principal': 'retry_principal_absent',
                'expected_version must identify the owner, target and positive revision using schema_version=1': 'version_invalid',
                'idempotency_key requires 16-128 printable ASCII characters and expected_version': 'retry_key_invalid',
                'memory module unavailable': 'owner_unavailable'}
    message = proposed.get('message')
    return dict(kind=proposed.get('kind') if proposed.get('kind') in kinds else 'unknown',
                reason=proposed.get('reason') if proposed.get('reason') in reasons else 'unknown',
                message_category=messages.get(message, 'unknown') if isinstance(message, str) else 'unknown',
                proposal_present=bool(proposal), proposal_pending=proposal.get('state') == 'pending',
                authoritative_content_unchanged=unchanged is True)


def review_action_headers(bearer, service, model):
    headers = {'Content-Type': 'application/json', 'Authorization': 'Bearer ' + bearer,
               'X-Aimee-Service-Authorization': 'Bearer ' + service}
    # Only the operator path asserts a human account. Model commands retain the
    # authenticated service principal and cannot gain user authority via payload.
    if not model:
        headers['X-Aimee-Caller-Subject'] = 'review_operator'
    return headers


def authenticated_reference_owner_action(server, path, payload, bearer, service, model=False):
    code = ('import http.client,json,os,ssl,sys,tempfile\n' +
            inspect.getsource(review_action_headers) + '''
a=json.load(sys.stdin)
i=json.load(open('/var/lib/aimee/kb-client-identity.json'))
with tempfile.TemporaryDirectory() as directory:
  for name in ('cert','key'):
    path=os.path.join(directory,name)
    with open(path,'w',opener=lambda p,f: os.open(p,f,0o600)) as out: out.write(i[name])
  context=ssl.create_default_context(cadata=i['ca'])
  context.load_cert_chain(os.path.join(directory,'cert'),os.path.join(directory,'key'))
  c=http.client.HTTPSConnection('aimee-kb',8745,context=context,timeout=70)
  h=review_action_headers(a['bearer'],a['service'],a['model'])
  c.request('POST',a['path'],json.dumps(a['body']),h)
  r=c.getresponse(); print(json.dumps([r.status,json.loads(r.read())]))
''')
    status, result = json.loads(command('docker', 'exec', '-i', server,
        'python3', '-c', code, data=json.dumps(dict(path=path,
        body=payload, bearer=bearer, service=service, model=model))))
    if status != 200:
        raise RuntimeError('authenticated owner action transport returned HTTP ' + str(status))
    return result


def correction_review_gate(kb, server, placement, output, profile='owner-client'):
    """Qualify selected KB owner model commands and its authenticated review path."""
    from types import SimpleNamespace
    gate = placement.Gate(SimpleNamespace(server=server.application, kb=kb.application,
        kb_store_db=kb.postgres, store_db=server.postgres))
    if profile not in ('owner-client', 'public-reference'):
        raise ValueError('unknown shared memory qualification profile')
    scope = 'review-e2e-' + uuid.uuid4().hex
    def check(name, passed, detail=None):
        gate.check(name, passed, detail)
        if not passed:
            raise RuntimeError(name)
    def action(verb, values, model=False):
        payload = dict(project=scope, scope_context=True)
        payload.update(values)
        return authenticated_reference_owner_action(server.application, '/v1/actions/memory.' + verb,
            payload, kb.env['AIMEE_KB_API_BEARER_TOKEN'], kb.service_identity, model)
    def model_command(name, values):
        if profile == 'owner-client':
            return gate.mcp_document(name, 'mutate', values)
        if values.get('verb') != 'update':
            raise RuntimeError('review fixture model command must be a declared update')
        payload = dict(values, view='mcp')
        payload.pop('verb', None)
        result = action('update', payload, model=True)
        check(name + ' owner envelope', isinstance(result, dict))
        return result
    try:
        recovery_requirements = dict(schema_version=1, task_revision=scope+'-recovery:1',
            query_mode='current_state', obligations=[dict(subject=scope+'-missing', relation='uses')],
            recovery_budget=dict(max_rounds=1, max_new_items=1, max_tokens=256,
                                 max_elapsed_ms=2000, max_cost_microunits=0))
        recovery_request = dict(query=scope, enable_observations=False, enable_approved_procedures=False,
                                evidence_requirements=recovery_requirements, execute_recovery=True)
        executed = action('assemble_typed_context', recovery_request)
        execution = executed.get('evidence_recovery', {}).get('execution', {})
        check('MR-05 authenticated host executes one bounded canonical recovery round',
              execution.get('rounds') == 1 and execution.get('new_items') == 0 and
              execution.get('cost_microunits') == 0 and bool(execution.get('attempts')) and
              executed.get('context_sufficiency') == 'insufficient')
        duplicate = action('assemble_typed_context', recovery_request)
        execution = duplicate.get('evidence_recovery', {}).get('execution', {})
        check('MR-05 durable duplicate attempt cannot reset the recovery budget',
              execution.get('state') == 'duplicate_blocked' and execution.get('rounds') == 0 and
              execution.get('new_items') == 0 and all(a.get('state') == 'duplicate_blocked' for a in execution.get('attempts', [])))
        created = action('store', dict(key='review-original', content='verified original',
            authority='user', tier='L2', confidence=0.95))
        check('review fixture has verified user authorship', created.get('status') == 'ok' and
            created.get('memory', {}).get('provenance_category') == 'user_stated')
        old_id = created['id']
        version = action('get', dict(id=old_id, include_version=True))['memory']['version']
        correction = dict(verb='update', store='kb', project=scope, id=str(old_id),
            content='reviewed model correction', authority='user', expected_version=version,
            idempotency_key=scope + '-retry')
        if profile == 'public-reference':
            unavailable = gate.mcp_document('Server MCP missing owner-client boundary', 'mutate', correction)
            check('Server MCP cannot fall back to shared HTTP without its owner client',
                  unavailable.get('status') == 'unavailable' and
                  unavailable.get('message') == 'memory bus service unavailable or unsupported' and
                  'proposal' not in unavailable)
        proposed = model_command('Selected owner creates linked model correction draft', correction)
        unchanged = action('get', dict(id=old_id))['memory']['content'] == 'verified original'
        check('model draft preserves authoritative current memory', proposed.get('kind') == 'review_required' and
            proposed.get('proposal', {}).get('state') == 'pending' and
            unchanged, safe_correction_summary(proposed, unchanged))
        proposal = proposed['proposal']
        pid, digest = proposal['proposal_id'], proposal['payload_digest']
        inspected = action('correction_proposals', dict(proposal_id=pid))['proposals']
        check('draft inspection preserves model authority and cap', len(inspected) == 1 and
            inspected[0]['origin_authority'] == 'model' and inspected[0]['draft']['confidence'] == 0.8)
        check('draft inspection obeys parent scope', action('correction_proposals',
            dict(proposal_id=pid, project='other-' + scope)).get('proposals') == [])
        command('docker', 'restart', kb.application)
        kb.start()
        # Container health checks KB locally. Wait for the same authenticated
        # host transport to read the restarted owner before any mutation.
        # Only this read is retried; conflicting mutations are never retried.
        if profile == 'owner-client':
            restored = gate.good('enrolled Server reaches restarted memory owner', gate.wait(
                'get', dict(store='kb', id=old_id, project=scope, include_version=True)))['memory']
        else:
            deadline = time.monotonic() + 180
            restored = None
            while time.monotonic() < deadline:
                try:
                    observed = action('get', dict(id=old_id, include_version=True))
                    if observed.get('status') == 'ok' and isinstance(observed.get('memory'), dict):
                        restored = observed['memory']
                        break
                except (RuntimeError, subprocess.SubprocessError):
                    pass
                time.sleep(1)
            check('authenticated host reaches restarted selected owner', restored is not None)
        check('qualified transport observes the exact target version after KB restart', restored.get('version') == version)
        replay = model_command('Owner model draft retry after KB restart', correction)
        retry_ok = (replay.get('proposal', {}).get('proposal_id') == pid and
            replay['proposal'].get('replayed') is True)
        if not retry_ok:
            # Fixed categories only: do not expose draft text, IDs or tokens.
            print('Review retry diagnostic: ' + json.dumps(dict(
                proposal_present=isinstance(replay.get('proposal'), dict),
                same_proposal=replay.get('proposal', {}).get('proposal_id') == pid,
                replayed=replay.get('proposal', {}).get('replayed') is True,
                conflict=replay.get('kind') == 'conflict',
                forbidden=replay.get('kind') == 'forbidden',
                unavailable=replay.get('kind') in ('unavailable', 'upstream_error', 'capability_absent'),
                review_required=replay.get('kind') == 'review_required')), flush=True)
        check('draft retry survives owner restart', retry_ok)
        check('restart and derived primary scope preserve target version',
            action('get', dict(id=old_id, include_version=True))['memory']['version'] == version)
        review = dict(proposal_id=pid, payload_digest=digest, expected_version=version, action='approve')
        check('direct service bearer cannot claim human review authority', kb.kb_request(
            '/v1/actions/memory.review_correction', dict(review, project=scope, authority='user'))[1].get('kind') == 'forbidden')
        check('unauthenticated HTTP cannot review a draft', kb.kb_request(
            '/v1/actions/memory.review_correction', dict(review, project=scope), authenticated=False)[0] == 401)
        check('review binds exact draft digest', action('review_correction',
            dict(review, payload_digest='0' * 64)).get('kind') == 'conflict')
        accepted = action('review_correction', review)
        check('verified KB review approves the draft', accepted.get('status') == 'ok' and
            accepted.get('proposal', {}).get('state') == 'approved')
        approved = accepted['proposal']
        new_id = approved['result_version']['record_id']
        check('approval separates model authorship from reviewer', approved['origin_authority'] == 'model' and
            approved['revision_authority'] == 'model' and approved['review_authority'] == 'user' and
            bool(approved.get('reviewer')) and bool(approved.get('decision_id')))
        current = action('get', dict(id=new_id))['memory']
        check('approved model version keeps recomputed confidence', current['content'] == 'reviewed model correction' and
            current['confidence'] == 0.8 and current['provenance_category'] == 'reviewed_model')
        check('approved extraction remains model authored', gate.sql(
            f"SELECT (actor_role='model' AND authority_rank=10 AND authenticated=0)::text FROM memory_fact_actors WHERE memory_id={int(new_id)}") == 'true')
        repeated = action('review_correction', review).get('proposal', {})
        check('review replay keeps one canonical commit', repeated.get('replayed') is True and
            repeated.get('review_commit_id') == approved['review_commit_id'])
        followup = dict(verb='update', store='kb', project=scope, id=new_id, content='rejected model follow-up')
        pending = model_command('Owner reviewed content requires another model review', followup)
        check('reviewed model text cannot be silently overwritten', pending.get('kind') == 'review_required' and
            pending.get('proposal', {}).get('state') == 'pending')
        reject = pending['proposal']
        rejected = action('review_correction', dict(proposal_id=reject['proposal_id'],
            payload_digest=reject['payload_digest'], expected_version=reject['target_version'], action='reject'))
        check('verified reviewer rejects the exact follow-up', rejected.get('status') == 'ok' and
            rejected.get('proposal', {}).get('state') == 'rejected')
        duplicate = model_command('Owner model command repeats rejected draft', followup)
        check('rejected draft cannot reopen through another model call',
            duplicate.get('proposal', {}).get('proposal_id') == reject['proposal_id'] and
            duplicate['proposal'].get('state') == 'rejected')
        check('review workflow retains exactly old and approved versions', gate.sql(
            f"SELECT count(*) FROM memories WHERE scope_type='project' AND scope_value='{scope}'") == '2')
        check('rejected draft never enters recall storage', gate.sql(
            f"SELECT count(*) FROM memories WHERE scope_value='{scope}' AND content='rejected model follow-up'") == '0')
        erasure = action('delete', dict(id=old_id, authority='user'))
        check('explicit erasure removes original proposal parent', erasure.get('status') == 'ok')
        check('parent erasure removes draft payload', action('correction_proposals', dict(proposal_id=pid)).get('proposals') == [])
        erased = model_command('Owner model command retries erased proposal', correction)
        check('erasure does not free a committed proposal retry key', erased.get('reason') == 'idempotent_result_unavailable')
    finally:
        (output / 'correction-review.json').write_text(json.dumps(gate.checks, indent=2) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--topology', choices=('T1', 'T2', 'T3'), required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--keep', action='store_true')
    parser.add_argument('--reference-memory-owner', type=Path,
                        help='explicit frozen external reference owner for compatibility gates; not shipped')
    # Each storage-agnostic gate runs in exactly one CI leg. These two switches
    # are how a leg declines a gate another leg owns; neither is a fast mode for
    # a single local run, which should run everything.
    parser.add_argument('--boot-only', action='store_true',
                        help='start every role and prove it boots on this storage (the KB '
                             'also stores a record), then stop: the application gates do not '
                             'depend on how PostgreSQL storage is backed and run in the '
                             'plain-storage legs')
    parser.add_argument('--skip-kb-gates', action='store_true',
                        help='boot the KB and prove it stores a record, but leave its direct '
                             'gates to the T1 leg, which runs them on the identical KB stack')
    parser.add_argument('--skip-kb-free-gate', action='store_true',
                        help='omit the KB-free personal memory gate on the standalone Server; '
                             'T3 runs that gate against the identical composition')
    parser.add_argument('--skip-provider-async-gates', action='store_true',
                        help='omit the provider-bound and async native memory gates; '
                             'T2 runs those identical gates on a linked Server')
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, AIMEE_RUNTIME_WEB_ENABLED='0', AIMEE_POSTGRES_VOLUME_MIB='512',
               COMPOSE_PROFILES='', EMBEDDER_MODEL='bekko-a25m',
               EMBEDDER_URL='https://aimee-embedder:8762', EMBEDDER_DIMS='384')
    for name in ('AIMEE_APPLICATION_IMAGE', 'AIMEE_POSTGRES_IMAGE', 'AIMEE_EMBEDDER_IMAGE'):
        if not env.get(name):
            parser.error(name + ' must name the candidate image')
        command('docker', 'image', 'inspect', env[name])
    stacks, checks = [], []

    def check(name, passed):
        checks.append(dict(name=name, passed=bool(passed)))
        print(('PASS ' if passed else 'FAIL ') + name, flush=True)
        if not passed:
            raise RuntimeError(name)

    try:
        kb = None
        if args.topology in ('T1', 'T2'):
            kb = Stack('kb', env, args.output, args.reference_memory_owner)
            stacks.append(kb)
            kb.start()
            check('KB application metadata contains no database or enrollment credential', application_metadata_is_private(kb))
            command('docker', 'exec', '-i', '-u', '1000', kb.application, 'aimee-kb',
                '--bootstrap-vault-stdin', data='AIMEE_KB_SERVICE_IDENTITY_TOKEN=' + kb.service_identity + '\0')
            command('docker', 'restart', kb.application)
            kb.start()
            code, body = kb.kb_request('/v1/health')
            check('KB boots with standardized PostgreSQL and local embedding', code == 200 and body.get('postgres_ok') is True)
            code, body = kb.kb_request('/v1/actions/memory.store', dict(key='shared-e2e-' + uuid.uuid4().hex,
                content='Synthetic shared deployment fixture'))
            check('KB shared memory module stores a record', code == 200 and body.get('status') == 'ok')
        if kb and not (args.boot_only or args.skip_kb_gates):
            code, preview = kb.kb_request('/v1/actions/memory.hygiene', dict(
                dry_run=True, scope=dict(type='global', value='_global'), max_rows=16))
            check('Direct KB hygiene accepts its authenticated action envelope',
                  code == 200 and preview.get('status') == 'ok' and preview.get('dry_run') is True
                  and isinstance(preview.get('findings'), list) and preview.get('rows_compared', 0) >= 1
                  and preview.get('canonical_writes') == 0 and preview.get('proposal_writes') == 0)
            code, rejected = kb.kb_request('/v1/actions/memory.hygiene', dict(
                dry_run=True, scope=dict(type='global', value='_global'), operation='delete'))
            # The KB action bridge returns HTTP 200 for domain refusal envelopes.
            check('Direct KB hygiene still rejects domain mutation arguments',
                  code == 200 and rejected.get('status') == 'error' and rejected.get('kind') == 'invalid_argument')
            code, rejected = kb.kb_request('/v1/actions/memory.verify_receipt', dict(prepared_receipt={}))
            check('Direct KB receipt verification reaches strict receipt validation',
                  code == 200 and rejected.get('status') == 'error'
                  and rejected.get('message') == 'prepared receipt does not match the supported schema')

            for confidence in (-1, 1.01, False, None, 'invalid', [], {}):
                code, body = kb.kb_request('/v1/actions/memory.store', dict(
                    key='invalid-confidence-e2e', content='Synthetic shared fixture',
                    confidence=confidence))
                check('Direct KB store rejects confidence ' + repr(confidence),
                      body.get('status') == 'error' and
                      'confidence must be between 0 and 1' in body.get('message', ''))
            code, body = kb.kb_request('/v1/search', dict(query='shared deployment fixture', scope='all', max_results=3))
            check('KB ranked search uses its local embedding service', code == 200 and isinstance(body.get('hits'), list))
            code, body = kb.kb_request('/v1/actions/memory.find_facts', dict(query='shared deployment fixture', limit=3, graph_code_fusion_state='on'))
            check('KB graph and memory retrieval survives the deepest worker path', code == 200 and isinstance(body.get('facts'), list))
            code, body = kb.kb_request('/v1/actions/memory.stats', dict(view='console'))
            check('KB memory statistics count the stored shared record',
                  code == 200 and body.get('status') == 'ok' and body.get('stats', {}).get('total', 0) >= 1)
            evidence_exact_identity_gate(kb, check)
            if args.reference_memory_owner:
                # These gates seed and read the frozen 1.0 owner's PostgreSQL
                # tables (typed facts, relations, lineage, embedding generations);
                # the shipped implementation keeps none of them.
                typed_context_budget_gate(kb, check)
                typed_source_version_gate(kb, check)
                linked_relation_input_gate(kb, check)
                relation_consumer_rebuild_gate(kb, check)
                future_index_admission_gate(kb, check)
                graph_intermediate_scope_gate(kb, check)
                legacy_query_eligibility_gate(kb, check)
                preview_source_version_gate(kb, check)
                lineage_release_gate(kb, check)
        if kb and args.skip_kb_gates and not args.boot_only and args.reference_memory_owner:
            # The direct T1 assertion gate initializes its own generation. T2
            # owns a different fresh KB, so skipping those assertions must not
            # skip the setup required by authenticated recovery below.
            activate_embedding_generation(kb, check, 'recovery-' + uuid.uuid4().hex)
        if args.topology in ('T2', 'T3'):
            server = Stack('server', env, args.output, args.reference_memory_owner)
            stacks.append(server)
            server.start()
            check('Server boots without a KB connection', True)
            check('Server application metadata contains no database or enrollment credential', application_metadata_is_private(server))
        if args.topology in ('T2', 'T3') and not args.boot_only:
            gate_script = ROOT / 'tests/e2e/memory-placement-e2e.py'
            common = ['--server', server.application, '--store-db', server.postgres]
            shipped_script = ROOT / 'tests/e2e/shipped-memory-e2e.py'
            if not args.skip_kb_free_gate:
                if args.reference_memory_owner:
                    command('python3', str(gate_script), *common, '--output', str(args.output / 'local-memory.json'), timeout=900)
                else:
                    command('python3', str(shipped_script), '--server', server.application,
                            '--output', str(args.output / 'local-memory.json'), timeout=900)
                check('KB-free personal memory regression gate', True)
            if kb:
                # The two projects retain separate stores, model identities and
                # Vaults. Only the optional KB application joins the API network.
                command('docker', 'network', 'connect', '--alias', 'aimee-kb',
                        server.project + '_default', kb.application)
                connection = command('docker', 'exec', '-u', '1000', kb.application,
                    'aimee-kb', 'enroll', '--host=aimee-kb', '--port=8745', '--scope=service:aimee-server')
                if not connection.startswith('aimee://') or '\n' in connection:
                    raise RuntimeError('KB enrollment did not return one connection string')
                # Exercise the same Vault-only config API used by Settings.
                spec = importlib.util.spec_from_file_location('memory_gate', gate_script)
                placement = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(placement)
                for key, value in [('kb_client_bearer_token', kb.env['AIMEE_KB_API_BEARER_TOKEN']),
                                   ('kb_service_identity_token', kb.service_identity),
                                   ('kb_connection_string', connection), ('kb_mode', 'remote')]:
                    reply = json.loads(command('docker', 'exec', '-i', server.application,
                        'python3', '-c', placement.HTTP, data=json.dumps(dict(method='POST',
                        path='/v1/config/set', body=dict(key=key, value=value)))))
                    if reply[0] != 200 or reply[1].get('status') != 'ok':
                        raise RuntimeError('KB connection config API failed for ' + key)
                    if key != 'kb_mode' and (reply[1].get('value') is not True or reply[1].get('secret') is not True):
                        raise RuntimeError('KB credential response was not redacted')
                command('docker', 'restart', server.application)
                server.start()
                if args.reference_memory_owner:
                    # The frozen 1.0 owner's own placement and correction gates
                    # read its PostgreSQL tables directly.
                    profile = 'public-reference'
                    correction_review_gate(kb, server, placement, args.output, profile)
                    check('Model correction drafts and authenticated decisions via ' + profile, True)
                    command('python3', str(gate_script), *common, '--kb', kb.application,
                        '--kb-store-db', kb.postgres, '--shared-profile', profile,
                        '--output', str(args.output / 'shared-memory.json'), timeout=900,
                        env=dict(os.environ, AIMEE_E2E_REFERENCE_BEARER=kb.env['AIMEE_KB_API_BEARER_TOKEN'],
                                 AIMEE_E2E_REFERENCE_SERVICE=kb.service_identity))
                    check('Shared memory qualification via ' + profile, True)
                else:
                    command('python3', str(shipped_script), '--server', server.application, '--kb', kb.application,
                        '--output', str(args.output / 'shared-memory.json'), timeout=900,
                        env=dict(os.environ, AIMEE_E2E_KB_BEARER=kb.env['AIMEE_KB_API_BEARER_TOKEN']))
                    check('Shared memory qualification via the shipped implementation', True)
                command('python3', str(ROOT / 'tests/e2e/instance-identity-e2e.py'),
                    '--server', server.application, '--kb', kb.application,
                    '--image', env['AIMEE_APPLICATION_IMAGE'], '--output', str(args.output / 'identity.json'))
                check('One application image and immutable first-boot identities', True)
            elif args.reference_memory_owner:
                # Both read and seed the 1.0 owner's user_memories tables.
                command('python3', str(ROOT / 'tests/e2e/local-model-memory-e2e.py'), *common,
                    '--embedder', server.embedder, '--output', str(args.output / 'semantic-memory.json'), timeout=600)
                check('Real local semantic recall, outage recovery and retirement gate', True)
                command('python3', str(ROOT / 'tests/e2e/memory-exploratory-e2e.py'), *common,
                    '--output', str(args.output / 'exploratory-memory.json'), timeout=300)
                check('Concurrent memory, exact IDs and supervised owner recovery gate', True)
            if not args.skip_provider_async_gates:
                command('python3', str(ROOT / 'tests/e2e/memory-provider-boundary-e2e.py'),
                    '--server', server.application, '--output', str(args.output / 'provider-boundary.json'), timeout=600)
                check('Provider-bound memory, constraints, tools and continuation gate', True)
                command('python3', str(ROOT / 'tests/e2e/memory-native-async-e2e.py'),
                    '--server', server.application,
                    '--shared-profile', 'public-reference' if args.reference_memory_owner else 'kb-link',
                    '--output', str(args.output / 'native-async.json'), timeout=600)
                check('Live asynchronous native memory refusal and recovery gate', True)
            if args.topology == 'T3' and not args.reference_memory_owner:
                command('python3', str(ROOT / 'tests/e2e/standalone-index-release-e2e.py'),
                    '--server', server.application, '--store-db', server.postgres,
                    '--output', str(args.output / 'standalone-index'), timeout=900)
                check('Standalone repository indexing, retained snapshots and SQL outage readiness', True)
            if env.get('AIMEE_MEMORY_HEALTH_FIXTURE') == '1':
                command('python3', str(ROOT / 'tests/e2e/memory-health-e2e.py'),
                    '--server', server.application, '--output', str(args.output / 'memory-health.json'), timeout=600)
                check('Receipt health persistence and public principal isolation gate', True)
    except (RuntimeError, subprocess.SubprocessError, ValueError, OSError) as error:
        checks.append(dict(name='topology completed', passed=False, error=str(error)))
        print('FAIL ' + str(error), flush=True)
        if os.environ.get('GITHUB_ACTIONS') == 'true':
            # The message is the sanitized error above; it never carries arguments or Docker output.
            passed = [row['name'] for row in checks if row['passed']]
            after = ('after "' + passed[-1] + '"') if passed else 'before any gate passed'
            print(f'::error title=e2e {args.topology} failed::{error} ({after})', flush=True)
    finally:
        (args.output / 'topology.json').write_text(json.dumps(checks, indent=2) + '\n')
        # Export only this fixed diagnostic grammar. Full Docker output may
        # contain bootstrap credentials, request bodies or SQL driver details.
        failures = []
        startup = []
        pattern = re.compile(r'memory data failure operation="([a-z-]{1,64})" trace=([0-9]+) status=([0-9]+) class=(internal|deadline|cancelled|store_unavailable|result_capacity|transaction_closed|sqlstate_[0-9A-Z]{5})(?=\s|$)')
        for stack in stacks:
            try:
                logs = subprocess.run(['docker', 'logs', '--tail', '2000', stack.application],
                    capture_output=True, text=True, timeout=15)
                # Only fixed categories, never raw logs, credential values or request data.
                text = (logs.stdout + logs.stderr).lower()
                categories = ('config module unavailable', 'module bus failed',
                              'memory capability unavailable', 'permission denied',
                              'connection refused', 'vault initialization failed',
                              'no such file or directory')
                states = {}
                for label, container in (('application', stack.application), ('embedder', stack.embedder)):
                    state = json.loads(command('docker', 'inspect', '--format', '{{json .State}}', container))
                    states[label] = safe_container_state(state)
                startup.append(dict(role=stack.role, states=states,
                                    categories=[category for category in categories if category in text],
                                    readiness=container_readiness_probe(stack),
                                    container_log=safe_startup_log_summary(logs.stdout + logs.stderr)))
                for operation, trace, status, kind in pattern.findall(logs.stdout + logs.stderr):
                    failures.append(dict(role=stack.role, operation=operation, trace=trace,
                                         status=int(status), error_class=kind))
            except (OSError, subprocess.SubprocessError, RuntimeError, ValueError, TypeError, KeyError):
                failures.append(dict(role=stack.role, diagnostics='unavailable'))
        (args.output / 'startup.json').write_text(json.dumps(startup, indent=2) + '\n')
        (args.output / 'memory-failures.json').write_text(json.dumps(failures, indent=2) + '\n')
        if not args.keep:
            for stack in reversed(stacks):
                stack.compose('down', '--volumes', '--remove-orphans')
        else:
            print('Retained disposable projects: ' + ', '.join(stack.project for stack in stacks))
    return 0 if checks and all(row['passed'] for row in checks) else 1


if __name__ == '__main__':
    raise SystemExit(main())
