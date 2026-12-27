import type { CSSProperties } from 'react';

export const fieldInput: CSSProperties = {
  padding: '6px 8px',
  borderRadius: '4px',
  border: '1px solid var(--sg-border-medium)',
  fontSize: '13px',
};

export const fieldInputMono: CSSProperties = {
  ...fieldInput,
  fontFamily: 'monospace',
};

export const fieldInputMonoFull: CSSProperties = {
  width: '100%',
  boxSizing: 'border-box',
  padding: '7px 9px',
  borderRadius: 6,
  border: '1px solid var(--sg-border-medium)',
  fontSize: 13,
  fontFamily: 'ui-monospace, monospace',
};

export const fieldLabel: CSSProperties = {
  display: 'block',
  fontSize: '11px',
  color: 'var(--sg-text-muted)',
  marginBottom: '4px',
  marginTop: '10px',
};

export const fieldTextarea: CSSProperties = {
  width: '100%',
  fontFamily: 'monospace',
  fontSize: '12px',
  padding: '6px 8px',
  border: '1px solid var(--sg-border-medium)',
  borderRadius: '4px',
  boxSizing: 'border-box',
  resize: 'vertical',
};
