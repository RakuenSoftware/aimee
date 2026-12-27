import { useCallback, useEffect, useRef, useState } from 'react';
import { apiGet } from '../api';
import { isAbortError } from '../../api/client';
import { useVisibilityInterval } from '../../hooks/useVisibilityInterval';

interface Component {
  name: string;
  ok: boolean;
  data?: Record<string, unknown>;
  error?: string;
}

interface Overview {
  schema?: string;
  generated_at?: string;
  degraded?: boolean;
  components?: Component[];
}

// S1 dashboard: renders the /v1/console/overview aggregate. The kb fans the
// telemetry read models in-process into a versioned, timestamped envelope with a
// per-component {ok, data|error}; this page renders each component as a card and
// surfaces the overall degraded state.
export default function ConsoleDashboard() {
  const [ov, setOv] = useState<Overview | null>(null);
  const [err, setErr] = useState('');
  const abortRef = useRef<AbortController | null>(null);

  const refresh = useCallback(async () => {
    abortRef.current?.abort();
    const controller = new AbortController();
    abortRef.current = controller;
    try {
      const next = await apiGet<Overview>('/v1/console/overview', { signal: controller.signal });
      if (controller.signal.aborted) return;
      setOv(next);
      setErr('');
    } catch (e) {
      if (controller.signal.aborted || isAbortError(e)) return;
      setErr(String(e));
    }
  }, []);

  useEffect(() => () => { abortRef.current?.abort(); }, []);

  useVisibilityInterval(() => {
    void refresh();
  }, 15000, { immediate: true });

  return (
    <section>
      <header className="kbc-dash-head">
        <h2>Dashboard</h2>
        {ov?.degraded && <span className="kbc-badge kbc-badge-warn">degraded</span>}
        {ov?.generated_at && <span className="kbc-ts">as of {ov.generated_at}</span>}
        <button onClick={refresh}>Refresh</button>
      </header>
      {err && <p className="kbc-error">overview unavailable: {err}</p>}
      <div className="kbc-cards">
        {(ov?.components ?? []).map((c) => (
          <ComponentCard key={c.name} c={c} />
        ))}
      </div>
    </section>
  );
}

function ComponentCard({ c }: { c: Component }) {
  return (
    <div className={`kbc-card ${c.ok ? '' : 'kbc-card-err'}`}>
      <div className="kbc-card-head">
        <span className="kbc-card-title">{c.name}</span>
        <span className={`kbc-badge ${c.ok ? 'kbc-badge-ok' : 'kbc-badge-err'}`}>
          {c.ok ? 'ok' : 'error'}
        </span>
      </div>
      {c.ok ? <DataGrid data={c.data ?? {}} /> : <p className="kbc-error">{c.error}</p>}
    </div>
  );
}

// DataGrid renders a flat object as label/value tiles; nested values are shown
// compactly as JSON so any component shape stays legible without a bespoke panel.
function DataGrid({ data }: { data: Record<string, unknown> }) {
  const entries = Object.entries(data);
  if (entries.length === 0) return <p className="kbc-muted">no data</p>;
  return (
    <dl className="kbc-kv">
      {entries.map(([k, v]) => (
        <div key={k} className="kbc-kv-row">
          <dt>{k}</dt>
          <dd>{typeof v === 'object' && v !== null ? JSON.stringify(v) : String(v)}</dd>
        </div>
      ))}
    </dl>
  );
}
