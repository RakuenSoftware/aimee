package mcp

import (
	"encoding/json"
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

type scriptTransport struct {
	mu     sync.Mutex
	sent   [][]byte
	recv   chan []byte
	closed bool
}

func newScriptTransport() *scriptTransport {
	return &scriptTransport{recv: make(chan []byte, 16)}
}

func (s *scriptTransport) Send(frame []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	cp := append([]byte(nil), frame...)
	s.sent = append(s.sent, cp)
	return nil
}

func (s *scriptTransport) Recv(timeout time.Duration) ([]byte, error) {
	t := time.NewTimer(timeout)
	defer t.Stop()
	select {
	case frame := <-s.recv:
		return frame, nil
	case <-t.C:
		return nil, ErrTimeout
	}
}

func (s *scriptTransport) Close() error {
	s.mu.Lock()
	s.closed = true
	s.mu.Unlock()
	return nil
}

func (s *scriptTransport) SentFrames() [][]byte {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([][]byte, len(s.sent))
	copy(out, s.sent)
	return out
}

func TestCallToolHandlesProgressNotifications(t *testing.T) {
	tr := newScriptTransport()
	client := NewClient(tr, 2*time.Second)

	tr.recv <- []byte(`{"jsonrpc":"2.0","method":"notifications/progress","params":{"progressToken":"p1","progress":50,"total":100}}`)
	tr.recv <- []byte(`{"jsonrpc":"2.0","id":1,"result":{"content":[{"type":"text","text":"done"}]}}`)

	res, err := client.CallToolWithControl("slow_scan", json.RawMessage(`{}`), time.Second, func() bool { return false })
	if err != nil {
		t.Fatalf("CallToolWithControl failed: %v", err)
	}
	if string(res) != `{"content":[{"type":"text","text":"done"}]}` {
		t.Fatalf("unexpected result: %s", string(res))
	}
}

func TestCallToolEmitsCancelledNotificationOnAbort(t *testing.T) {
	tr := newScriptTransport()
	client := NewClient(tr, 2*time.Second)

	var cancelled atomic.Bool
	go func() {
		time.Sleep(80 * time.Millisecond)
		cancelled.Store(true)
	}()

	_, err := client.CallToolWithControl("slow_scan", json.RawMessage(`{}`), 2*time.Second, cancelled.Load)
	if !errors.Is(err, ErrCancelled) {
		t.Fatalf("expected ErrCancelled, got %v", err)
	}
	sent := tr.SentFrames()
	if len(sent) < 2 {
		t.Fatalf("expected request + notifications/cancelled frames, got %d", len(sent))
	}
	var note map[string]any
	if err := json.Unmarshal(sent[len(sent)-1], &note); err != nil {
		t.Fatalf("decode notification: %v", err)
	}
	if note["method"] != "notifications/cancelled" {
		t.Fatalf("expected notifications/cancelled, got %v", note)
	}
	params := note["params"].(map[string]any)
	if int(params["requestId"].(float64)) != 1 {
		t.Fatalf("expected requestId=1, got %v", params["requestId"])
	}
}

func TestPluginCallTimeoutEnvOverride(t *testing.T) {
	t.Setenv("AIMEE_MCP_PLUGIN_TIMEOUT_MS", "120000")
	if got := PluginCallTimeout(); got != 120*time.Second {
		t.Fatalf("got %v, want 120s", got)
	}
	t.Setenv("AIMEE_MCP_PLUGIN_TIMEOUT_MS", "not-a-number")
	if got := PluginCallTimeout(); got != callTimeout {
		t.Fatalf("invalid env should fall back to %v, got %v", callTimeout, got)
	}
	t.Setenv("AIMEE_MCP_PLUGIN_TIMEOUT_MS", "99999999")
	if got := PluginCallTimeout(); got != maxPluginTimeout {
		t.Fatalf("should clamp to %v, got %v", maxPluginTimeout, got)
	}
}
