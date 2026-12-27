import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { type ConfigMap } from '../setup/configApi';
import { computeReadiness, stepsRemaining } from '../setup/readiness';
import { fetchSetupReadinessSignals } from '../setup/readinessSignals';
import { requestOpenWizard, isDismissed, isSetupDismissed, SETUP_UPDATED_EVENT } from '../setup/setupState';

/* Header chip: "Setup — N left". Reads GET /api/config once (and again whenever
 * the wizard reports a change or the window regains focus), computes readiness
 * against the cloned project inventory, and shows how many required steps remain.
 * Hidden entirely once ready. Clicking it opens the wizard. On first load, if the
 * instance is not ready and the wizard hasn't been dismissed, it auto-opens the
 * wizard once. Pending first-boot account setup ignores the old unscoped Finish flag; a normal
 * close is remembered only for its authenticated instance/account scope,
 * which changes after reinstalling the server at the same address. */

export default function SetupChip() {
  const [cfg, setCfg] = useState<ConfigMap | null>(null);
  const [accountReady, setAccountReady] = useState(false);
  const [dismissalScope, setDismissalScope] = useState<string>();
  const [projectCount, setProjectCount] = useState(0);
  const [hostsConnected, setHostsConnected] = useState(0);
  const [gitIdentityReady, setGitIdentityReady] = useState(false);

  const mountedRef = useRef(true);
  const reqIdRef = useRef(0);
  useEffect(() => {
    mountedRef.current = true;
    return () => { mountedRef.current = false; };
  }, []);

  const load = useCallback(() => {
    const reqId = ++reqIdRef.current;
    void fetchSetupReadinessSignals()
      .then(({ config, account, projectCount: projects, hostCount: hosts, gitIdentityReady: identity }) => {
        if (!mountedRef.current || reqId !== reqIdRef.current) return;
        setCfg(config);
        setAccountReady(account.complete);
        setDismissalScope(account.dismissal_scope);
        setProjectCount(projects);
        setHostsConnected(hosts);
        setGitIdentityReady(identity);
      })
      .catch(() => { /* ignore transient readiness load error */ });
  }, []);

  useEffect(() => { load(); }, [load]);

  useEffect(() => {
    const onUpdate = () => load();
    window.addEventListener(SETUP_UPDATED_EVENT, onUpdate);
    window.addEventListener('focus', onUpdate);
    return () => {
      window.removeEventListener(SETUP_UPDATED_EVENT, onUpdate);
      window.removeEventListener('focus', onUpdate);
    };
  }, [load]);

  const readiness = useMemo(
    () => (cfg ? computeReadiness(cfg, { accountReady, projectCount, hostsConnected, gitIdentityReady }) : null),
    [cfg, accountReady, projectCount, hostsConnected, gitIdentityReady],
  );

  // A browser's old Finish flag cannot complete a fresh server's account setup.
  const autoOpened = useRef(false);
  useEffect(() => {
    if (readiness && !readiness.ready && !(isSetupDismissed(dismissalScope) || (accountReady && isDismissed())) && !autoOpened.current) {
      autoOpened.current = true;
      requestOpenWizard();
    }
  }, [readiness, accountReady, dismissalScope]);

  if (!readiness || readiness.ready) return null;

  const n = stepsRemaining(readiness);
  return (
    <button
      onClick={requestOpenWizard}
      title="Finish setting up this instance"
      style={{
        display: 'flex', alignItems: 'center', gap: 6, padding: '3px 10px',
        borderRadius: 12, cursor: 'pointer', fontSize: 12.5, whiteSpace: 'nowrap',
        background: 'var(--sg-warning-bg)', color: 'var(--sg-warning)', border: '1px solid var(--sg-warning-bg)',
      }}
    >
      <span aria-hidden>⚙️</span> Setup — {n} left
    </button>
  );
}
