import { Component, type ErrorInfo, type ReactNode } from 'react';

// Contains page-level render errors so the shell and other routes keep working
// instead of unmounting the entire application to a blank screen.
export default class PageErrorBoundary extends Component<{ children: ReactNode }, { error: Error | null }> {
  state: { error: Error | null } = { error: null };

  static getDerivedStateFromError(error: Error) {
    return { error };
  }

  componentDidCatch(error: Error, info: ErrorInfo) {
    console.error('Page render error', error, info);
  }

  render() {
    if (this.state.error) {
      return (
        <div style={{ padding: '24px', fontFamily: 'var(--sg-font-sans)', color: 'var(--sg-text-muted)' }}>
          <div style={{ fontSize: '15px', fontWeight: 600, color: 'var(--sg-danger-dark)', marginBottom: '8px' }}>
            This page hit an error and couldn’t render.
          </div>
          <div style={{ fontSize: '13px', color: 'var(--sg-text-faint)', marginBottom: '12px' }}>
            Other pages still work — use the navigation to switch. Details below.
          </div>
          <pre style={{
            fontSize: '12px', color: 'var(--sg-danger)', background: 'var(--sg-danger-bg)', border: '1px solid var(--sg-danger-bg)',
            borderRadius: '6px', padding: '10px', overflow: 'auto', whiteSpace: 'pre-wrap',
          }}>
            {this.state.error.message}
          </pre>
          <button
            onClick={() => this.setState({ error: null })}
            style={{
              marginTop: '12px', padding: '6px 14px', background: 'var(--sg-surface)', color: 'var(--sg-text-secondary)',
              border: '1px solid var(--sg-border-medium)', borderRadius: '4px', cursor: 'pointer', fontSize: '13px',
            }}
          >
            Retry
          </button>
        </div>
      );
    }
    return this.props.children;
  }
}
