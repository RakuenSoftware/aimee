"""Decisions of the first-boot memory provisioning command, without running it."""
import hashlib
import importlib.util
import json
import os
import socket
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    'memory_provision', Path(__file__).resolve().parents[2] / 'deploy/container/memory-provision.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

HEALTH = {'status': 'ok', 'dim': 4, 'embedding_identity': {'model': 'm'}, 'embedding_identity_digest': 'sha256:new'}


class Accounts(unittest.TestCase):
    def test_runtime_account_is_always_served_and_a_kb_has_one_owner(self):
        self.assertEqual(module.accounts('server', None), ['aimee'])
        self.assertEqual(module.accounts('server', 'alice, bob'), ['aimee', 'alice', 'bob'])
        self.assertEqual(module.accounts('server', 'alice,aimee'), ['alice', 'aimee'])
        self.assertEqual(module.accounts('kb', 'alice,bob'), ['aimee'])

    def test_invalid_lists_are_refused(self):
        for value in ('a,a', 'has space', ','.join(f'u{i}' for i in range(40)), 'x' * 200):
            with self.assertRaises(module.Refused):
                module.accounts('server', value)


class BrowserAccounts(unittest.TestCase):
    def home(self, work, identities, bootstrap=None, replaced=False):
        home = Path(work); (home / 'webchat').mkdir()
        (home / 'webchat/identities').write_text(identities)
        if bootstrap: (home / 'webchat/bootstrap-user').write_text('generated:' + bootstrap + '\n')
        if replaced: (home / 'webchat/bootstrap-replaced').write_text('')
        return home

    def test_usable_browser_logins_are_served_without_being_listed(self):
        with tempfile.TemporaryDirectory() as work:
            home = self.home(work, 'alice:$y$j9T$abc\nlocked:!$y$j9T$abc\nnopass:\nstar:*\nbob:$6$xyz\n', 'aimee-1a2b')
            self.assertEqual(module.browser_logins(home), ['aimee-1a2b', 'alice', 'bob'])
            self.assertEqual(module.served_accounts('server', 'aimee', home), 'aimee,aimee-1a2b,alice,bob')
            self.assertEqual(module.served_accounts('server', 'bob,carol', home), 'aimee,bob,carol,aimee-1a2b,alice')
            self.assertEqual(module.served_accounts('kb', 'aimee', home), 'aimee')

    def test_replaced_first_boot_login_and_missing_record_serve_nothing_extra(self):
        with tempfile.TemporaryDirectory() as work:
            home = self.home(work, 'alice:$y$abc\n', 'aimee-1a2b', replaced=True)
            self.assertEqual(module.browser_logins(home), ['alice'])
        with tempfile.TemporaryDirectory() as work:
            self.assertEqual(module.browser_logins(Path(work)), [])
            self.assertEqual(module.served_accounts('server', None, Path(work)), 'aimee')

    def test_configured_accounts_win_when_more_than_the_limit_exist(self):
        with tempfile.TemporaryDirectory() as work:
            home = self.home(work, ''.join(f'user{i:02d}:$y$abc\n' for i in range(40)))
            log, module.log = module.log, lambda message: None
            try:
                served = module.served_accounts('server', 'aimee,vip', home).split(',')
            finally:
                module.log = log
            self.assertEqual(len(served), 32)
            self.assertEqual(served[:3], ['aimee', 'vip', 'user00'])


class LiveAccountPolicyUpgrade(unittest.TestCase):
    def test_existing_inputs_require_account_policy_before_reprepare(self):
        with tempfile.TemporaryDirectory() as work:
            inputs = Path(work)
            database = inputs / 'database.json'
            original = {'host_subject_grants': {'aimee': {'installed': True}}}
            database.write_text(json.dumps(original))
            self.assertTrue(module.pam_registry_changed('server', inputs))
            self.assertFalse(module.pam_registry_changed('kb', inputs))
            updated = dict(original, pam_account_registry=module.pam_registry_policy())
            database.write_text(json.dumps(updated))
            self.assertFalse(module.pam_registry_changed('server', inputs))
            self.assertEqual(json.loads(database.read_text())['host_subject_grants'], original['host_subject_grants'])


class Policy(unittest.TestCase):
    RECORDED = {'accounts': ['aimee', 'alice'], 'embedding_provider_identity_digest': 'sha256:old', 'node': 'n'}

    def test_unspecified_parts_keep_the_recorded_value(self):
        desired = module.desired_policy('server', self.RECORDED, None, None)
        self.assertEqual(module.policy_changes(self.RECORDED, desired), [])

    def test_changed_accounts_and_provider_are_reported(self):
        desired = module.desired_policy('server', self.RECORDED, 'bob', HEALTH)
        self.assertEqual(desired, {'accounts': ['aimee', 'bob'], 'shared_scopes': [],
                                   'embedding_provider_identity_digest': 'sha256:new', 'typed_facts': None,
                                   'retrieval_health': None})
        self.assertEqual(module.policy_changes(self.RECORDED, desired), ['accounts', 'embedding provider'])

    def test_first_provisioning_without_an_embedder_has_no_provider(self):
        desired = module.desired_policy('server', None, None, None)
        self.assertEqual(desired, {'accounts': ['aimee'], 'shared_scopes': [],
                                   'embedding_provider_identity_digest': None, 'typed_facts': None,
                                   'retrieval_health': None})

    def test_kb_serves_global_and_each_declared_scope(self):
        self.assertEqual(module.shared_scopes('server', 'project:apollo'), [])
        self.assertEqual(module.shared_scopes('kb', None), ['global', 'project:*', 'workspace:*'])
        self.assertEqual(module.shared_scopes('kb', 'project:*'), ['global', 'project:*'])
        self.assertEqual(module.shared_scopes('kb', 'project:apollo, workspace:w1'),
                         ['global', 'project:apollo', 'workspace:w1'])
        self.assertEqual(module.shared_scopes('kb', 'project:apollo,global'), ['project:apollo', 'global'])
        for value in ('apollo', 'project:', 'user:alice', 'project:a b', 'project:_global', 'project:x,project:x',
                      ','.join(f'project:p{i}' for i in range(120))):
            with self.assertRaises(module.Refused):
                module.shared_scopes('kb', value)

    def test_changed_shared_scopes_are_reported_and_unspecified_ones_kept(self):
        recorded = {'accounts': ['aimee'], 'shared_scopes': ['global', 'project:apollo'],
                    'embedding_provider_identity_digest': 'sha256:old', 'node': 'n'}
        kept = module.desired_policy('kb', recorded, None, None, None)
        self.assertEqual(module.policy_changes(recorded, kept), [])
        wider = module.desired_policy('kb', recorded, None, None, 'project:apollo,project:zephyr')
        self.assertEqual(wider['shared_scopes'], ['global', 'project:apollo', 'project:zephyr'])
        self.assertEqual(module.policy_changes(recorded, wider), ['shared scopes'])
        # inputs written before shared scopes were recorded count as serving none
        legacy = {'accounts': ['aimee'], 'embedding_provider_identity_digest': None, 'node': 'n'}
        self.assertEqual(module.policy_changes(legacy, module.desired_policy('kb', legacy, None, None, None)), [])

    def test_supplied_identity_must_be_a_health_document(self):
        self.assertIsNone(module.supplied_identity(b''))
        self.assertIsNone(module.supplied_identity(b' \n'))
        self.assertEqual(module.supplied_identity(json.dumps(HEALTH).encode()), HEALTH)
        for raw in (b'not json', b'[]', b'{"status": "ok"}', b'{"embedding_identity": {}}'):
            with self.assertRaises(module.Refused):
                module.supplied_identity(raw)

    def test_incomplete_saved_inputs_are_not_silently_replaced(self):
        with tempfile.TemporaryDirectory() as work:
            inputs = Path(work) / 'inputs-server'
            self.assertIsNone(module.recorded_policy(inputs))
            inputs.mkdir()
            with self.assertRaises(module.Refused):
                module.recorded_policy(inputs)
            (inputs / 'OPERATOR_POLICY_SAFE.json').write_text(json.dumps(self.RECORDED))
            self.assertEqual(module.recorded_policy(inputs), dict(self.RECORDED, typed_facts=None,
                                                                  retrieval_health=None))
            (inputs / 'TYPED_FACTS.json').write_text(json.dumps({'model': 'm', 'upstream': 'http://127.0.0.1:9/v1'}))
            self.assertEqual(module.recorded_policy(inputs)['typed_facts']['model'], 'm')
            (inputs / 'RETRIEVAL_HEALTH.json').write_text(json.dumps({'enabled': True}))
            self.assertEqual(module.recorded_policy(inputs)['retrieval_health'], {'enabled': True})

    def test_retrieval_health_is_an_opt_in_server_policy(self):
        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop('AIMEE_MEMORY_HEALTH_ENABLED', None)
            os.environ.pop('AIMEE_MEMORY_HEALTH_SAMPLE_PPM', None)
            self.assertIsNone(module.retrieval_health('server'))
            os.environ['AIMEE_MEMORY_HEALTH_ENABLED'] = '1'
            self.assertEqual(module.retrieval_health('server'), {'enabled': True})
            # A KB keeps no provider receipts of a user's turns.
            self.assertIsNone(module.retrieval_health('kb'))
            os.environ['AIMEE_MEMORY_HEALTH_SAMPLE_PPM'] = '250000'
            self.assertEqual(module.retrieval_health('server'), {'enabled': True, 'sample_ppm': 250000})
            for bad in ('0', '1000001', 'half'):
                os.environ['AIMEE_MEMORY_HEALTH_SAMPLE_PPM'] = bad
                with self.assertRaises(module.Refused):
                    module.retrieval_health('server')
            os.environ['AIMEE_MEMORY_HEALTH_SAMPLE_PPM'] = ''
            recorded = dict(self.RECORDED, typed_facts=None, retrieval_health=None)
            desired = module.desired_policy('server', recorded, None, None)
            self.assertEqual(module.policy_changes(recorded, desired), ['retrieval health'])

    def test_an_instance_with_a_synthesis_model_selects_typed_facts(self):
        env = {'SYNTHESIS_ENDPOINT': 'https://aimee-llm:8761/v1', 'SYNTHESIS_MODEL': 'gemma-4-E4B',
               'SYNTHESIS_CA_FILE': '/run/ca.pem', 'SYNTHESIS_CERT_FILE': '/run/c.pem',
               'SYNTHESIS_KEY_FILE': '/run/c.key'}
        log = module.log
        module.log = lambda message: None
        try:
            with patch.dict(os.environ, env, clear=False):
                # A Server processes its account's personal memory as a KB its shared memory.
                self.assertEqual(module.typed_facts('server'), module.typed_facts('kb'))
                self.assertEqual(module.typed_facts('kb'), {
                    'model': 'gemma-4-E4B', 'upstream': 'https://aimee-llm:8761/v1', 'ca_file': '/run/ca.pem',
                    'cert_file': '/run/c.pem', 'key_file': '/run/c.key'})
                with patch.dict(os.environ, {'AIMEE_MEMORY_TYPED_FACTS': 'off'}):
                    self.assertIsNone(module.typed_facts('kb'))
                with patch.dict(os.environ, {'SYNTHESIS_KEY_FILE': ''}):
                    self.assertIsNone(module.typed_facts('kb'))
                # Managed model services: the KB's own sidecar identity, as its client uses.
                with patch.dict(os.environ, {'AIMEE_MODEL_SERVICES_ENABLED': '1', 'SYNTHESIS_CA_FILE': '',
                                             'SYNTHESIS_CERT_FILE': '', 'SYNTHESIS_KEY_FILE': ''}):
                    managed = module.typed_facts('kb')
                    self.assertEqual(managed['cert_file'], '/run/aimee-model-tls/synthesis/client/client.pem')
                    self.assertEqual(managed['key_file'], '/run/aimee-model-tls/synthesis/client/client.key')
                with patch.dict(os.environ, {'SYNTHESIS_ENDPOINT': 'http://models.example:8000'}):
                    self.assertIsNone(module.typed_facts('kb'))
                with patch.dict(os.environ, {'SYNTHESIS_ENDPOINT': 'http://127.0.0.1:8000'}):
                    self.assertEqual(module.typed_facts('kb')['upstream'], 'http://127.0.0.1:8000/v1')
                recorded = dict(self.RECORDED, typed_facts=None)
                desired = module.desired_policy('kb', recorded, None, None)
                self.assertEqual(module.policy_changes(recorded, desired), ['typed facts'])
                # Multi-account Server keeps accounts[0] == RUNTIME_USER (immutable
                # aims-db attribution policy); aims-db provisions per-account workers
                # for every served account directly.
                server_desired = module.desired_policy('server', recorded, 'aimee,alice', None)
                self.assertEqual(server_desired['accounts'], ['aimee', 'alice'])
                self.assertNotIn('account', server_desired['typed_facts'])
                self.assertEqual(module.policy_changes(recorded, server_desired), ['typed facts'])
        finally:
            module.log = log


class Placeholder(unittest.TestCase):
    def setUp(self):
        self.owned = module.owned
        module.owned = lambda path: None  # ownership needs root; the decisions do not

    def tearDown(self):
        module.owned = self.owned

    def test_off_creates_only_mount_points_and_they_can_be_replaced_later(self):
        with tempfile.TemporaryDirectory() as work:
            installed, prefix = Path(work) / 'private-memory/server', Path(work) / 'volume/server'
            module.placeholder(installed, prefix)
            for base in (installed, prefix):
                self.assertEqual(sorted(path.name for path in base.iterdir()), ['etc', 'run', 'state'])
            self.assertFalse((prefix / 'bin/launch-resource').exists())  # nothing the entrypoint would activate
            module.remove_placeholder(installed)
            self.assertFalse(installed.exists())
            module.remove_placeholder(installed)  # nothing there is fine

    def test_directories_holding_files_are_never_removed(self):
        with tempfile.TemporaryDirectory() as work:
            installed = Path(work) / 'private-memory/server'
            module.placeholder(installed, Path(work) / 'volume/server')
            (installed / 'state/records').write_text('memory')
            with self.assertRaises(module.Refused):
                module.remove_placeholder(installed)
            self.assertEqual((installed / 'state/records').read_text(), 'memory')

    def test_off_leaves_an_existing_installation_untouched(self):
        with tempfile.TemporaryDirectory() as work:
            installed = Path(work) / 'private-memory/server'
            installed.mkdir(parents=True)
            (installed / 'installation.json').write_text('{}')
            module.placeholder(installed, Path(work) / 'volume/server')
            self.assertEqual([path.name for path in installed.iterdir()], ['installation.json'])
            self.assertFalse((Path(work) / 'volume').exists())


class Staleness(unittest.TestCase):
    def test_installation_prepared_from_other_executables_is_stale(self):
        with tempfile.TemporaryDirectory() as work:
            bundle, prefix, public = Path(work) / 'bundle', Path(work) / 'prefix', Path(work) / 'public-exe'
            (bundle / 'bin').mkdir(parents=True)
            prefix.mkdir()
            (bundle / 'provision').mkdir()
            (bundle / 'provision/prepare.py').write_bytes(b'provisioner')
            public.write_bytes(b'public')
            files = {}
            for relative, name in module.BUNDLE_COPIES.items():
                (bundle / 'bin' / name).write_bytes(name.encode())
                files[relative] = hashlib.sha256(name.encode()).hexdigest()
            manifest = {'files': files, 'container_provisioner_sha256': hashlib.sha256(b'provisioner').hexdigest(), 'container_public_executables': {
                str(public): {'sha256': hashlib.sha256(b'public').hexdigest(), 'prepared_copy': 'x'}}}
            (prefix / 'overlay-manifest.json').write_text(json.dumps(manifest))
            reasons = module.stale_reasons(prefix, 'server', bundle)
            # Only the resource binary, which this fixture cannot place at its image path, may differ.
            self.assertEqual([reason for reason in reasons if 'aimee-server' not in reason], [])
            (bundle / 'provision/prepare.py').write_bytes(b'new launcher')
            self.assertIn('memory launcher provisioner differs', module.stale_reasons(prefix, 'server', bundle))
            (bundle / 'provision/prepare.py').write_bytes(b'provisioner')
            del manifest['container_provisioner_sha256']
            (prefix / 'overlay-manifest.json').write_text(json.dumps(manifest))
            self.assertIn('memory launcher provisioner differs', module.stale_reasons(prefix, 'server', bundle))
            (bundle / 'bin/aims-db-module').write_bytes(b'newer release')
            public.write_bytes(b'newer public')
            reasons = module.stale_reasons(prefix, 'server', bundle)
            self.assertIn('memory executable aims-db-module differs', reasons)
            self.assertIn(f'{public} differs', reasons)


class RunningApplication(unittest.TestCase):
    def test_only_a_listening_bus_socket_counts_as_running(self):
        with tempfile.TemporaryDirectory() as work:
            home = Path(work)
            self.assertFalse(module.application_running('server', home))
            path = home / 'server-module-bus.sock'
            listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            listener.bind(str(path))
            self.assertFalse(module.application_running('server', home))  # bound, nobody listening
            listener.listen(1)
            self.assertTrue(module.application_running('server', home))
            listener.close()
            self.assertFalse(module.application_running('server', home))  # stale socket file


class RunningApplicationProvision(unittest.TestCase):
    """A repeated `up` against a running application never fails for a policy-only change."""

    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        root = Path(self.work.name)
        self.saved = {name: getattr(module, name) for name in (
            'ROOT', 'HOME', 'BUNDLE', 'owned', 'recorded_policy', 'stale_reasons', 'application_running',
            'install_home', 'prepare', 'served_accounts')}
        module.ROOT, module.HOME, module.BUNDLE = root / 'volume', root / 'home', root / 'bundle'
        for path in (module.ROOT / 'server', module.HOME / 'private-memory/server', module.BUNDLE / 'provision'):
            path.mkdir(parents=True)
        (module.BUNDLE / 'provision/prepare.py').write_text('')
        (module.HOME / 'private-memory/server/installation.json').write_text('{}')
        (module.ROOT / 'server/overlay-manifest.json').write_text('{}')
        inputs = module.HOME / 'private-memory/inputs-server'
        inputs.mkdir()
        (inputs / 'database.json').write_text(json.dumps({'pam_account_registry': module.pam_registry_policy()}))
        module.owned = lambda path: None
        import shutil, types
        self.saved_shutil = module.shutil
        module.shutil = types.SimpleNamespace(**{name: getattr(shutil, name) for name in dir(shutil)
                                                 if not name.startswith('__')})
        module.shutil.chown = lambda *args, **kwargs: None  # ownership needs the runtime user
        module.recorded_policy = lambda inputs: {'accounts': ['aimee'], 'embedding_provider_identity_digest': None,
                                                 'node': 'n', 'shared_scopes': []}
        module.served_accounts = lambda role, value, home: 'aimee,first-boot-login'
        module.install_home = lambda prefix: None
        module.application_running = lambda role, *args: True
        self.prepared = []
        module.prepare = lambda *args: self.prepared.append(args)

    def tearDown(self):
        for name, value in self.saved.items():
            setattr(module, name, value)
        module.shutil = self.saved_shutil
        self.work.cleanup()

    def test_a_new_login_waits_for_the_next_start(self):
        module.stale_reasons = lambda prefix, role: []
        self.assertEqual(module.provision('server'), 'deferred')
        self.assertEqual(self.prepared, [])

    def test_a_stale_installation_still_needs_a_stop(self):
        module.stale_reasons = lambda prefix, role: ['the image changed']
        with self.assertRaises(module.Refused):
            module.provision('server')
        self.assertEqual(self.prepared, [])


class RetiredQdrantPruning(unittest.TestCase):
    def test_prunes_only_retired_namespace_collections(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            old_db = root / 'old.json'
            new_db = root / 'new.json'
            old_db.write_text(json.dumps({'qdrant': {'endpoint_env': 'AIMEE_QDRANT_URL', 'namespace': '11111111-2222-3333-4444-555555555555'}}))
            new_db.write_text(json.dumps({'qdrant': {'endpoint_env': 'AIMEE_QDRANT_URL', 'namespace': 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee'}}))
            deleted_urls = []

            class FakeResp:
                def __init__(self, body, status=200):
                    self._body = body
                    self.status = status
                def read(self):
                    return self._body
                def __enter__(self):
                    return self
                def __exit__(self, *args):
                    return False

            def fake_urlopen(req, timeout=10):
                if req.get_method() == 'DELETE':
                    deleted_urls.append(req.full_url)
                    return FakeResp(b'{"result":true}')
                payload = {'result': {'collections': [
                    {'name': 'aims_11111111222233334444555555555555_receipts_v1'},
                    {'name': 'aims_11111111222233334444555555555555_g_abc'},
                    {'name': 'aims_aaaaaaaabbbbccccddddeeeeeeeeeeee_receipts_v1'},
                    {'name': 'unrelated_collection'},
                ]}}
                return FakeResp(json.dumps(payload).encode())

            with patch.dict(os.environ, {'AIMEE_QDRANT_URL': 'http://qdrant.local:6333'}), \
                 patch('urllib.request.urlopen', side_effect=fake_urlopen):
                count = module.prune_retired_qdrant_collections(old_db, new_db)
            self.assertEqual(count, 2)
            self.assertEqual(deleted_urls, [
                'http://qdrant.local:6333/collections/aims_11111111222233334444555555555555_receipts_v1',
                'http://qdrant.local:6333/collections/aims_11111111222233334444555555555555_g_abc',
            ])

    def test_preserves_qdrant_namespace_across_regenerations(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            prev, fresh = root / 'prev', root / 'fresh'
            prev.mkdir(); fresh.mkdir()
            (prev / 'database.json').write_text(json.dumps({'qdrant': {'namespace': '11111111-2222-3333-4444-555555555555'}}))
            (fresh / 'database.json').write_text(json.dumps({'qdrant': {'namespace': '99999999-8888-7777-6666-555555555555'}}))
            with patch.object(module, 'owned', lambda path: None):
                self.assertTrue(module.preserve_qdrant_namespace(fresh, prev))
                self.assertEqual(json.loads((fresh / 'database.json').read_text())['qdrant']['namespace'],
                                 '11111111-2222-3333-4444-555555555555')
                self.assertFalse(module.preserve_qdrant_namespace(fresh, None))

    def test_saved_embedding_health_reuses_recorded_embedder_identity_for_plain_reprepare(self):
        with tempfile.TemporaryDirectory() as work:
            prev = Path(work) / 'prev'
            prev.mkdir()
            identity = {'schema_version': 1, 'model': 'bekko-a25m', 'dimensions': 384}
            (prev / 'OPERATOR_POLICY_SAFE.json').write_text(json.dumps({
                'embedding_provider_identity_digest': 'sha256:abc',
            }))
            (prev / 'database.json').write_text(json.dumps({
                'embeddings': {'expected_identity': identity},
            }))
            reconstructed = module.saved_embedding_health(prev, 'sha256:abc')
            self.assertEqual(reconstructed, {
                'status': 'ok',
                'dim': 384,
                'embedding_identity': identity,
                'embedding_identity_digest': 'sha256:abc',
            })
            self.assertIsNone(module.saved_embedding_health(prev, 'sha256:different'))
            self.assertIsNone(module.saved_embedding_health(None, 'sha256:abc'))

    def test_resource_binary_and_manifest_respect_prefix_and_embedded_overrides(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            custom_bin = root / 'aimee-server'
            custom_bin.write_text('#!/bin/sh\n')
            custom_manifest = root / 'embedded.modules'
            custom_manifest.write_text('server\t/usr/libexec/aimee-modules/aimee-module-server\n')
            custom_grants = root / 'embedded'
            custom_grants.mkdir()
            with patch.dict(os.environ, {
                'AIMEE_RESOURCE_BINARY': str(custom_bin),
                'AIMEE_MODULE_MANIFEST': str(custom_manifest),
                'AIMEE_MODULE_GRANT_SRC': str(custom_grants),
            }, clear=False):
                self.assertEqual(module.resource_binary('server'), custom_bin)
                self.assertEqual(module.module_manifest_path('server'), custom_manifest)
                self.assertEqual(module.module_grant_dir('server'), custom_grants)

    def test_browser_logins_preserves_activated_trusted_proxy_accounts(self):
        with tempfile.TemporaryDirectory() as work:
            home = Path(work)
            (home / 'private-memory').mkdir()
            (home / 'private-memory' / 'pam-accounts.json').write_text(json.dumps({
                'schema_version': 1,
                'node': '11111111-2222-3333-4444-555555555555',
                'accounts': ['admin', 'virant'],
            }))
            self.assertEqual(module.browser_logins(home), ['admin', 'virant'])


class EmbeddedHostStateSync(unittest.TestCase):
    """Bare-metal embedded hosts have no Docker bind mounts over /opt/aims-memory/<role>/state."""

    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        root = Path(self.work.name)
        self.saved = {name: getattr(module, name) for name in (
            'ROOT', 'HOME', 'BUNDLE', 'owned', 'owned_tree', 'recorded_policy', 'stale_reasons',
            'application_running', 'install_home', 'prepare', 'served_accounts', 'seal_embedded_prefix', 'log')}
        module.ROOT, module.HOME, module.BUNDLE = root / 'volume', root / 'home', root / 'bundle'
        for path in (
            module.ROOT / 'server/etc',
            module.ROOT / 'server/state/native-db',
            module.HOME / 'private-memory/server/etc/keys',
            module.HOME / 'private-memory/server/state/native-db',
            module.HOME / 'private-memory/server/run',
            module.HOME / 'private-memory/inputs-server',
            module.BUNDLE / 'provision',
        ):
            path.mkdir(parents=True, exist_ok=True)
        (module.BUNDLE / 'provision/prepare.py').write_text('')
        (module.HOME / 'private-memory/server/installation.json').write_text('{}')
        (module.HOME / 'private-memory/server/etc/keys/source-owner.key').write_bytes(b'k' * 32)
        (module.HOME / 'private-memory/inputs-server/database.json').write_text(
            json.dumps({'pam_account_registry': module.pam_registry_policy()}))
        self.manifest = {
            'role': 'server',
            'image_packaging': {'schema_version': 1},
            'container_install': {'mutable_directories': ['etc', 'state', 'run']},
        }
        (module.ROOT / 'server/overlay-manifest.json').write_text(json.dumps(self.manifest))
        module.owned = lambda path: None
        module.owned_tree = lambda path: None
        module.log = lambda message: None
        module.seal_embedded_prefix = lambda prefix: None
        import shutil, types
        self.saved_shutil = module.shutil
        module.shutil = types.SimpleNamespace(**{name: getattr(shutil, name) for name in dir(shutil)
                                                 if not name.startswith('__')})
        module.shutil.chown = lambda *args, **kwargs: None
        module.recorded_policy = lambda inputs: {'accounts': ['aimee'], 'embedding_provider_identity_digest': None,
                                                 'node': 'n', 'shared_scopes': []}
        module.served_accounts = lambda role, value, home: 'aimee'
        module.install_home = lambda prefix: None
        module.application_running = lambda role, *args: False

        def fake_prepare(role, prefix, inputs, adopt):
            # Mimic prepare.py --adopt-source-owner: adopts source-owner.key into etc/
            # and leaves prefix/state/native-db as an empty placeholder.
            (prefix / 'etc/keys').mkdir(parents=True, exist_ok=True)
            (prefix / 'etc/database.json').write_text('{}')
            (prefix / 'etc/keys/source-owner.key').write_bytes(b'k' * 32)
            (prefix / 'state/native-db').mkdir(parents=True, exist_ok=True)
            (prefix / 'state/memory-health').mkdir(parents=True, exist_ok=True)
            (prefix / 'overlay-manifest.json').write_text(json.dumps(self.manifest))

        module.prepare = fake_prepare

    def tearDown(self):
        for name, value in self.saved.items():
            setattr(module, name, value)
        module.shutil = self.saved_shutil
        self.work.cleanup()

    def test_embedded_update_restores_live_retired_state_and_syncs_home(self):
        # Live host DB + erasure-authority reside under /opt/aims-memory/server/state
        live_db = module.ROOT / 'server/state/native-db/storage.rocksdb'
        live_db.mkdir(parents=True)
        (live_db / 'IDENTITY').write_text('owner-uuid-6cda1726\n')
        (module.ROOT / 'server/state/native-db/vectors.redb').write_bytes(b'live-vectors-v2')
        erasure = module.ROOT / 'server/state/erasure-authority'
        erasure.mkdir(parents=True)
        (erasure / 'ledger.bin').write_bytes(b'erasure-ledger')
        # Stale home backup still has older snapshot and no erasure-authority
        stale_db = module.HOME / 'private-memory/server/state/native-db/storage.rocksdb'
        stale_db.mkdir(parents=True)
        (stale_db / 'IDENTITY').write_text('owner-uuid-6cda1726\n')
        (module.HOME / 'private-memory/server/state/native-db/vectors.redb').write_bytes(b'stale-vectors-v1')

        saw_synced_home_before_prepare = []
        orig_prepare = module.prepare

        def checking_prepare(role, prefix, inputs, adopt):
            saw_synced_home_before_prepare.append((
                (adopt / 'state/native-db/vectors.redb').read_bytes(),
                (adopt / 'state/erasure-authority/ledger.bin').read_bytes(),
            ))
            orig_prepare(role, prefix, inputs, adopt)

        module.prepare = checking_prepare
        module.stale_reasons = lambda prefix, role: ['aimee-server differs']
        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': 'embedded'}, clear=False):
            self.assertEqual(module.provision('server'), 'update')

        self.assertEqual(saw_synced_home_before_prepare, [(b'live-vectors-v2', b'erasure-ledger')])

        # Prefix state kept live native-db + erasure-authority AND preserved new skeleton subdir
        self.assertEqual((module.ROOT / 'server/state/native-db/vectors.redb').read_bytes(), b'live-vectors-v2')
        self.assertEqual((module.ROOT / 'server/state/erasure-authority/ledger.bin').read_bytes(), b'erasure-ledger')
        self.assertTrue((module.ROOT / 'server/state/memory-health').is_dir())
        # Durable home copy is now synced to match live host state
        self.assertEqual((module.HOME / 'private-memory/server/state/native-db/vectors.redb').read_bytes(),
                         b'live-vectors-v2')
        self.assertEqual((module.HOME / 'private-memory/server/state/erasure-authority/ledger.bin').read_bytes(),
                         b'erasure-ledger')
        self.assertFalse((module.ROOT / '.retired-server').exists())

    def test_embedded_update_falls_back_to_installed_state_when_prefix_was_empty_or_absent(self):
        # Simulate wiped /opt/aims-memory/server while /var/lib/aimee/private-memory/server/state survives
        saved_db = module.HOME / 'private-memory/server/state/native-db/storage.rocksdb'
        saved_db.mkdir(parents=True)
        (saved_db / 'IDENTITY').write_text('owner-uuid-6cda1726\n')
        (module.HOME / 'private-memory/server/state/native-db/vectors.redb').write_bytes(b'home-vectors')
        module.stale_reasons = lambda prefix, role: ['aimee-server differs']

        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': 'embedded'}, clear=False):
            self.assertEqual(module.provision('server'), 'update')

        self.assertEqual((module.ROOT / 'server/state/native-db/storage.rocksdb/IDENTITY').read_text(),
                         'owner-uuid-6cda1726\n')
        self.assertEqual((module.ROOT / 'server/state/native-db/vectors.redb').read_bytes(), b'home-vectors')

    def test_embedded_current_self_heals_empty_prefix_and_mirrors_live_state_when_stopped(self):
        saved_db = module.HOME / 'private-memory/server/state/native-db/storage.rocksdb'
        saved_db.mkdir(parents=True)
        (saved_db / 'IDENTITY').write_text('owner-uuid-6cda1726\n')
        module.stale_reasons = lambda prefix, role: []

        # Prefix state is empty placeholder -> self-heals from installed/state
        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': 'embedded'}, clear=False):
            self.assertEqual(module.provision('server'), 'current')
        self.assertEqual((module.ROOT / 'server/state/native-db/storage.rocksdb/IDENTITY').read_text(),
                         'owner-uuid-6cda1726\n')

        # Now prefix state advances -> mirrored back into installed/state on next stopped restart
        (module.ROOT / 'server/state/native-db/vectors.redb').write_bytes(b'new-live-data')
        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': 'embedded'}, clear=False):
            self.assertEqual(module.provision('server'), 'current')
        self.assertEqual((module.HOME / 'private-memory/server/state/native-db/vectors.redb').read_bytes(),
                         b'new-live-data')

        # While running, do not copy live mutating DB files
        (module.ROOT / 'server/state/native-db/vectors.redb').write_bytes(b'mutating-while-live')
        module.application_running = lambda role, *args: True
        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': 'embedded'}, clear=False):
            self.assertEqual(module.provision('server'), 'current')
        self.assertEqual((module.HOME / 'private-memory/server/state/native-db/vectors.redb').read_bytes(),
                         b'new-live-data')

    def test_container_update_keeps_prefix_state_as_empty_placeholder(self):
        # Non-embedded (Docker) relies on bind mounts and must NOT copy state into the RO volume
        saved_db = module.HOME / 'private-memory/server/state/native-db/storage.rocksdb'
        saved_db.mkdir(parents=True)
        (saved_db / 'IDENTITY').write_text('docker-owner\n')
        module.stale_reasons = lambda prefix, role: ['aimee-server differs']

        with patch.dict(os.environ, {'AIMEE_DEPLOYMENT_PROFILE': ''}, clear=False):
            self.assertEqual(module.provision('server'), 'update')

        self.assertFalse(module._dir_has_files(module.ROOT / 'server/state'))
        self.assertEqual((module.HOME / 'private-memory/server/state/native-db/storage.rocksdb/IDENTITY').read_text(),
                         'docker-owner\n')

    def test_sync_refuses_symlinks_in_state_tree(self):
        bad_link = module.HOME / 'private-memory/server/state/escape'
        bad_link.symlink_to('/etc/passwd')
        with self.assertRaises(module.Refused):
            module.sync_embedded_host_state(module.ROOT / 'server', module.HOME / 'private-memory/server')


if __name__ == '__main__':
    unittest.main()
