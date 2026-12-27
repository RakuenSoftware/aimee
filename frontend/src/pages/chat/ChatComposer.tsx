import { forwardRef, useImperativeHandle, useRef, useState, type ReactNode } from 'react';
import { AutoGrowTextarea, Button, tokens } from '@rakuensoftware/smoothgui';

export interface ChatComposerHandle {
  /** Clear the composer if its trimmed contents still equal `text`. */
  clearIfMatches: (text: string) => void;
  /** Restore `text` into the composer only if it is currently empty. */
  restoreIfEmpty: (text: string) => void;
  /** Focus the composer textarea. */
  focus: () => void;
}

export interface ChatComposerProps {
  retainedDraft?: string;
  onDismissRetainedDraft: () => void;
  /** Invoked with the trimmed message text. Returns true if accepted/cleared immediately. */
  onSend: (text: string) => boolean;
  steering: boolean;
  busy: boolean;
  disabled: boolean;
  /** Session preference controls rendered between the retained-draft banner and the input bar. */
  children?: ReactNode;
}

/** Isolated message composer so keystrokes never re-render the Chat page or IRTranscript. */
const ChatComposer = forwardRef<ChatComposerHandle, ChatComposerProps>(function ChatComposer(
  { retainedDraft, onDismissRetainedDraft, onSend, steering, busy, disabled, children },
  ref,
) {
  const [inputText, setInputText] = useState('');
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  useImperativeHandle(ref, () => ({
    clearIfMatches: (text: string) => {
      setInputText(current => (current.trim() === text ? '' : current));
    },
    restoreIfEmpty: (text: string) => {
      setInputText(current => current || text);
    },
    focus: () => {
      textareaRef.current?.focus();
    },
  }), []);

  function submit() {
    const text = inputText.trim();
    if (!text) return;
    if (onSend(text)) {
      setInputText('');
    }
  }

  function handleKeyDown(e: React.KeyboardEvent<HTMLTextAreaElement>) {
    if (e.key === 'Enter' && !e.shiftKey) {
      e.preventDefault();
      submit();
    }
  }

  const label = steering ? 'Steer' : 'Send';

  return (
    <>
      {retainedDraft && retainedDraft !== inputText && (
        <aside
          role="status"
          style={{
            padding: '8px 16px', flexShrink: 0, minWidth: 0, maxHeight: 160,
            overflowY: 'auto', borderTop: `1px solid ${tokens.borderLight}`,
          }}
        >
          <span>Unsent message retained for this conversation.</span>
          <details>
            <summary>View unsent message</summary>
            <pre style={{ maxHeight: 96, overflow: 'auto', whiteSpace: 'pre-wrap', overflowWrap: 'anywhere' }}>
              {retainedDraft}
            </pre>
          </details>
          <button
            type="button"
            onClick={() => {
              setInputText(current => (current ? `${retainedDraft}\n\n${current}` : retainedDraft));
              onDismissRetainedDraft();
            }}
          >
            Restore unsent message
          </button>
        </aside>
      )}

      {children}

      {/* Input area */}
      <div style={{
        padding: '12px 16px', background: tokens.surfaceAlt, borderTop: `1px solid ${tokens.border}`,
        display: 'flex', gap: '8px', flexShrink: 0,
      }}>
        <AutoGrowTextarea
          ref={textareaRef}
          value={inputText}
          onChange={setInputText}
          onKeyDown={handleKeyDown}
          maxHeight={200}
          placeholder={steering ? 'Steer the running turn…' : 'Type a message…'}
          title="Shift+Enter for newline"
          style={{ flex: 1, minHeight: '44px' }}
          onFocus={e => (e.target.style.borderColor = tokens.primary)}
          onBlur={e => (e.target.style.borderColor = tokens.borderMedium)}
          autoFocus
        />
        <Button
          variant="primary"
          busy={busy}
          disabled={disabled}
          onClick={submit}
          title={steering ? 'Interrupt the running turn and continue with this message' : 'Send'}
          style={{
            padding: '10px 12px', minHeight: 44, alignSelf: 'flex-end', flexShrink: 0, background: tokens.primary,
            color: tokens.surface, border: 'none', borderRadius: '6px',
            cursor: 'pointer', fontSize: '14px', whiteSpace: 'nowrap',
          }}
        >
          {busy ? (
            <span style={{ display: 'inline-flex', alignItems: 'center', gap: '8px' }}>
              <span className="chat-send-spinner" aria-hidden="true" />
              {label}
            </span>
          ) : label}
        </Button>
      </div>
    </>
  );
});

export default ChatComposer;
