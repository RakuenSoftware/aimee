import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Link } from 'react-router-dom';
import { apiGet, apiSend } from '../api';
import { isAbortError } from '../../api/client';
import { usePendingKeys } from '../../hooks/usePendingKeys';

interface MemoryRow {
  id: number;
  tier: string;
  kind: string;
  key: string;
  content: string;
  confidence: number;
  lifecycle: string;
  review_reason: string;
  scope_type: string;
  scope_value: string;
  created_at: string;
  updated_at: string;
}

interface MemoryReviewResponse {
  memories: MemoryRow[];
  count: number;
}

export default function Memories() {
  const [rows, setRows] = useState<MemoryRow[]>([]);
  const [filter, setFilter] = useState('review');
  const pending = usePendingKeys<number>();
  const [error, setError] = useState('');
  const loadAbortRef = useRef<AbortController | null>(null);

  const load = useCallback(async () => {
    loadAbortRef.current?.abort();
    const controller = new AbortController();
    loadAbortRef.current = controller;
    try {
      const result = await apiGet<MemoryReviewResponse>('/v1/console/memories', { signal: controller.signal });
      if (controller.signal.aborted) return;
      setRows(result.memories ?? []);
      setError('');
    } catch (e) {
      if (controller.signal.aborted || isAbortError(e)) return;
      setError(String(e));
    }
  }, []);

  useEffect(() => {
    void load();
    return () => {
      loadAbortRef.current?.abort();
    };
  }, [load]);

  const visible = useMemo(() => rows.filter((row) => {
    if (filter === 'all') return true;
    if (filter === 'review') return row.lifecycle === 'pending' || row.lifecycle === 'rejected';
    return row.lifecycle === filter;
  }), [rows, filter]);

  async function decide(row: MemoryRow, action: 'reject' | 'restore') {
    const reason = action === 'reject'
      ? window.prompt('Why is this memory wrong? This reason is retained with its tombstone.', row.review_reason || '')
      : '';
    if (action === 'reject' && reason === null) return;
    await pending.run(row.id, async () => {
      try {
        await apiSend('POST', '/v1/console/memories/review', {
          memory_id: row.id,
          action,
          reason: reason || undefined,
        });
        await load();
      } catch (e) {
        setError(String(e));
      }
    });
  }

  return (
    <section>
      <h1>Legacy memory review</h1>
      <p className="kbc-muted">
        This page requires the legacy memory review owner and its row IDs. Native memory uses the separate administration page. Rejecting creates durable negative
        memory, keeps the row out of recall, and refuses automatic re-extraction until a human restores it.
      </p>
      <p><Link to="/memory">Open native memory administration</Link></p>
      <div style={{ display: 'flex', gap: 8, alignItems: 'center', marginBottom: 14 }}>
        <label>Show{' '}
          <select value={filter} onChange={(e) => setFilter(e.target.value)}>
            <option value="review">Needs attention</option>
            <option value="active">Active</option>
            <option value="pending">Pending</option>
            <option value="rejected">Rejected</option>
            <option value="archived">Archived</option>
            <option value="all">All history</option>
          </select>
        </label>
        <button onClick={() => void load()}>Refresh</button>
        <span className="kbc-muted">{visible.length} shown</span>
      </div>
      {error && <p className="kbc-error">{error}</p>}
      <table className="kbc-table">
        <thead>
          <tr><th>Memory</th><th>State</th><th>Scope</th><th>Confidence</th><th>Action</th></tr>
        </thead>
        <tbody>
          {visible.map((row) => (
            <tr key={row.id}>
              <td style={{ maxWidth: 620 }}>
                <div><strong>{row.key}</strong> <code>memory:{row.id}</code></div>
                <div style={{ whiteSpace: 'pre-wrap', marginTop: 4 }}>{row.content}</div>
                {row.review_reason && <div className="kbc-error">Reason: {row.review_reason}</div>}
                <small className="kbc-muted">{row.tier} · {row.kind} · updated {row.updated_at}</small>
              </td>
              <td><span className={`kbc-badge ${row.lifecycle === 'active' ? 'kbc-badge-ok' : row.lifecycle === 'rejected' ? 'kbc-badge-err' : 'kbc-badge-warn'}`}>{row.lifecycle}</span></td>
              <td><code>{row.scope_type}:{row.scope_value}</code></td>
              <td>{row.confidence.toFixed(2)}</td>
              <td>
                {row.lifecycle === 'rejected' ? (
                  <button disabled={pending.isPending(row.id)} onClick={() => void decide(row, 'restore')}>Restore</button>
                ) : row.lifecycle === 'active' || row.lifecycle === 'pending' ? (
                  <button disabled={pending.isPending(row.id)} onClick={() => void decide(row, 'reject')}>Reject</button>
                ) : null}
              </td>
            </tr>
          ))}
          {visible.length === 0 && <tr><td colSpan={5} className="kbc-muted">No memories match this view.</td></tr>}
        </tbody>
      </table>
    </section>
  );
}
