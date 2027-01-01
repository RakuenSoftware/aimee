package mcp

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os/exec"
	"sync"
	"time"
)

// Errors this package returns. Callers distinguish "the plugin said no" from
// "the plugin is not reachable": the first is a tool result, the second takes
// the module out of service until the plugin comes back.
var (
	ErrTransport = errors.New("mcp: transport failed")
	ErrProtocol  = errors.New("mcp: protocol violation")
	ErrTimeout   = errors.New("mcp: timed out")
	ErrCancelled = errors.New("mcp: cancelled")
)

// Transport carries newline-delimited JSON-RPC frames to one plugin.
//
// This mirrors the C transport vtable in
// src/modules/protocols/include/aimee/protocols/mcp/mcp_client.h (send/recv/close)
// on purpose: the Go module is proven against the C client, and a matching seam
// is what lets a conformance test drive both with the same script.
type Transport interface {
	// Send writes one frame. The frame must not contain an embedded newline.
	Send(frame []byte) error
	// Recv blocks up to timeout for one complete frame. A timeout returns
	// ErrTimeout rather than an empty frame, so a caller cannot mistake
	// "nothing yet" for "an empty answer".
	Recv(timeout time.Duration) ([]byte, error)
	// Close releases the transport. Safe on a partially initialised transport
	// and safe to call more than once.
	Close() error
}

// StdioTransport runs the plugin as a child process and speaks over its stdin
// and stdout. The child's stderr is inherited so a crash surfaces in this
// process's logs rather than being swallowed.
type boundedStderr struct {
	mu    sync.Mutex
	max   int
	buf   bytes.Buffer
	trunc bool
	tee   io.Writer
}

func (b *boundedStderr) Write(p []byte) (int, error) {
	b.mu.Lock()
	if rem := b.max - b.buf.Len(); rem > 0 {
		if len(p) > rem {
			_, _ = b.buf.Write(p[:rem])
			b.trunc = true
		} else {
			_, _ = b.buf.Write(p)
		}
	} else if len(p) > 0 {
		b.trunc = true
	}
	tee := b.tee
	b.mu.Unlock()
	if tee != nil {
		_, _ = tee.Write(p)
	}
	return len(p), nil
}

func (b *boundedStderr) Excerpt() (string, bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.buf.String(), b.trunc
}

type StdioTransport struct {
	cmd    *exec.Cmd
	stdin  io.WriteCloser
	stdout *bufio.Reader
	stderr *boundedStderr

	mu     sync.Mutex
	closed bool
	done   chan struct{}

	// frames carries lines off a reader goroutine so Recv can honour a timeout.
	// A blocking Read on a child's pipe is not otherwise interruptible, and a
	// module that cannot time out a wedged plugin is a module that wedges.
	frames chan []byte
	readEr chan error
}

const maxStdioLineBytes = 16 << 20

// NewStdioTransport starts argv in dir (dir may be empty for the current
// directory) and returns a transport over its stdio.
func NewStdioTransport(argv []string, dir string, stderr io.Writer) (*StdioTransport, error) {
	if len(argv) == 0 {
		return nil, fmt.Errorf("%w: empty argv", ErrTransport)
	}
	cmd := exec.Command(argv[0], argv[1:]...)
	cmd.Dir = dir
	stderrCap := &boundedStderr{max: 16 * 1024, tee: stderr}
	cmd.Stderr = stderrCap

	stdin, err := cmd.StdinPipe()
	if err != nil {
		return nil, fmt.Errorf("%w: stdin: %v", ErrTransport, err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		stdin.Close()
		return nil, fmt.Errorf("%w: stdout: %v", ErrTransport, err)
	}
	if err := cmd.Start(); err != nil {
		stdin.Close()
		return nil, fmt.Errorf("%w: start %s: %v", ErrTransport, argv[0], err)
	}

	t := &StdioTransport{
		cmd:    cmd,
		stdin:  stdin,
		stdout: bufio.NewReaderSize(stdout, 1<<16),
		stderr: stderrCap,
		done:   make(chan struct{}),
		frames: make(chan []byte, 8),
		readEr: make(chan error, 1),
	}
	go t.readLoop()
	return t, nil
}

func (t *StdioTransport) readBoundedLine() ([]byte, error) {
	var buf []byte
	for {
		frag, err := t.stdout.ReadSlice('\n')
		if len(buf)+len(frag) > maxStdioLineBytes {
			return nil, fmt.Errorf("stdio line exceeds %d bytes", maxStdioLineBytes)
		}
		buf = append(buf, frag...)
		if err != bufio.ErrBufferFull {
			return buf, err
		}
	}
}

func (t *StdioTransport) readLoop() {
	defer close(t.frames)
	for {
		line, err := t.readBoundedLine()
		if len(line) > 0 {
			select {
			case t.frames <- bytes.TrimRight(line, "\r\n"):
			case <-t.done:
				return
			}
		}
		if err != nil {
			select {
			case t.readEr <- err:
			default:
			}
			return
		}
	}
}

func (t *StdioTransport) Send(frame []byte) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.closed {
		return fmt.Errorf("%w: send on closed transport", ErrTransport)
	}
	if bytes.ContainsAny(frame, "\r\n") {
		return fmt.Errorf("%w: frame contains a newline", ErrProtocol)
	}
	wire := make([]byte, len(frame)+1)
	copy(wire, frame)
	wire[len(frame)] = '\n'
	if _, err := t.stdin.Write(wire); err != nil {
		return fmt.Errorf("%w: write: %v", ErrTransport, err)
	}
	return nil
}

func (t *StdioTransport) Recv(timeout time.Duration) ([]byte, error) {
	if timeout <= 0 {
		return nil, ErrTimeout
	}
	timer := time.NewTimer(timeout)
	defer timer.Stop()
	select {
	case frame, ok := <-t.frames:
		if !ok {
			select {
			case err := <-t.readEr:
				return nil, fmt.Errorf("%w: read: %v", ErrTransport, err)
			default:
				return nil, fmt.Errorf("%w: transport closed", ErrTransport)
			}
		}
		return frame, nil
	case <-timer.C:
		return nil, ErrTimeout
	}
}

func (t *StdioTransport) Close() error {
	t.mu.Lock()
	if t.closed {
		t.mu.Unlock()
		return nil
	}
	t.closed = true
	close(t.done)
	t.mu.Unlock()

	t.stdin.Close()
	if t.cmd.Process != nil {
		_ = t.cmd.Process.Kill()
		_ = t.cmd.Wait()
	}
	return nil
}

// --- JSON-RPC 2.0 framing -------------------------------------------------

type rpcRequest struct {
	JSONRPC string `json:"jsonrpc"`
	ID      uint64 `json:"id"`
	Method  string `json:"method"`
	Params  any    `json:"params,omitempty"`
}

type rpcError struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

type rpcNotification struct {
	JSONRPC string `json:"jsonrpc"`
	Method  string `json:"method"`
	Params  any    `json:"params,omitempty"`
}

type rpcResponse struct {
	JSONRPC string          `json:"jsonrpc"`
	ID      uint64          `json:"id"`
	Method  string          `json:"method,omitempty"`
	Result  json.RawMessage `json:"result,omitempty"`
	Error   *rpcError       `json:"error,omitempty"`
}

// StderrExcerpt returns bounded captured child stderr and whether it truncated.
func (t *StdioTransport) StderrExcerpt() (string, bool) {
	if t.stderr == nil {
		return "", false
	}
	return t.stderr.Excerpt()
}

// Tool is one callable the plugin advertises. The field names match MCP's
// tools/list shape so the JSON decodes directly.
type Tool struct {
	Name        string          `json:"name"`
	Description string          `json:"description"`
	InputSchema json.RawMessage `json:"inputSchema"`
	// Annotations carries MCP's optional behaviour hints (readOnlyHint,
	// destructiveHint). It is the only machine-readable signal about what a
	// tool actually does, so it is what the permission ceiling is checked
	// against.
	Annotations json.RawMessage `json:"annotations"`
}

// Client is a session with exactly ONE plugin. One plugin per module is the
// governing rule, so this deliberately holds a single transport and has no
// notion of a registry: the module instance IS the scope.
type Client struct {
	transport Transport
	timeout   time.Duration

	// callMu serialises whole request/response round trips.
	//
	// The bus runtime allows up to 16 in-flight invocations per module, but one
	// plugin is one pair of pipes. Two concurrent round trips would interleave
	// on the same reader, and since each skips frames whose id is not its own,
	// they would consume each other's responses and both block until the
	// deadline. Serialising is correct rather than merely safe here: a stdio
	// MCP server has no request concurrency to exploit.
	callMu sync.Mutex

	mu     sync.Mutex
	nextID uint64
	tools  []Tool
	ready  bool
}

// NewClient wraps a transport. timeout bounds every individual request.
func NewClient(transport Transport, timeout time.Duration) *Client {
	if timeout <= 0 {
		timeout = 30 * time.Second
	}
	return &Client{transport: transport, timeout: timeout, nextID: 1}
}

// call performs one request/response round trip.
//
// Frames whose id does not match the outstanding request are skipped rather
// than treated as the answer: MCP servers may interleave notifications (which
// carry no id) with responses, and reading one as a result would return the
// wrong body under load rather than failing.
func (c *Client) call(method string, params any) (json.RawMessage, error) {
	return c.callWithControl(method, params, c.timeout, nil)
}

func (c *Client) sendCancelled(id uint64, reason string) {
	frame, err := json.Marshal(rpcNotification{
		JSONRPC: "2.0",
		Method:  "notifications/cancelled",
		Params: map[string]any{
			"requestId": id,
			"reason":    reason,
		},
	})
	if err == nil {
		_ = c.transport.Send(frame)
	}
}

func (c *Client) callWithControl(method string, params any, timeout time.Duration, cancelled func() bool) (json.RawMessage, error) {
	c.callMu.Lock()
	defer c.callMu.Unlock()

	if timeout <= 0 {
		timeout = c.timeout
	}
	if cancelled != nil && cancelled() {
		return nil, fmt.Errorf("%w: %s", ErrCancelled, method)
	}

	c.mu.Lock()
	id := c.nextID
	c.nextID++
	c.mu.Unlock()

	frame, err := json.Marshal(rpcRequest{JSONRPC: "2.0", ID: id, Method: method, Params: params})
	if err != nil {
		return nil, fmt.Errorf("%w: encode %s: %v", ErrProtocol, method, err)
	}
	if err := c.transport.Send(frame); err != nil {
		return nil, err
	}

	deadline := time.Now().Add(timeout)
	const cancelPollSlice = 50 * time.Millisecond
	for {
		if cancelled != nil && cancelled() {
			c.sendCancelled(id, "caller cancelled")
			return nil, fmt.Errorf("%w: %s", ErrCancelled, method)
		}
		remaining := time.Until(deadline)
		if remaining <= 0 {
			c.sendCancelled(id, "deadline exceeded")
			return nil, fmt.Errorf("%w: %s", ErrTimeout, method)
		}
		wait := remaining
		if cancelled != nil && wait > cancelPollSlice {
			wait = cancelPollSlice
		}
		raw, err := c.transport.Recv(wait)
		if err != nil {
			if errors.Is(err, ErrTimeout) && cancelled != nil && time.Now().Before(deadline) {
				continue
			}
			if errors.Is(err, ErrTimeout) {
				c.sendCancelled(id, "deadline exceeded")
			}
			return nil, err
		}
		var resp rpcResponse
		if err := json.Unmarshal(raw, &resp); err != nil {
			// A frame we cannot parse is not necessarily ours; keep waiting
			// until the deadline rather than failing the call on a stray line.
			continue
		}
		if resp.ID == 0 && resp.Method == "notifications/progress" {
			// Progress notification indicates live server work; keep waiting.
			continue
		}
		if resp.ID != id {
			continue
		}
		if resp.Error != nil {
			return nil, fmt.Errorf("%w: %s: %s (%d)", ErrProtocol, method, resp.Error.Message,
				resp.Error.Code)
		}
		return resp.Result, nil
	}
}

// Initialize performs the MCP handshake. It must succeed before ListTools.
func (c *Client) Initialize(clientName, clientVersion string) error {
	params := map[string]any{
		"protocolVersion": "2024-11-05",
		"capabilities":    map[string]any{},
		"clientInfo":      map[string]any{"name": clientName, "version": clientVersion},
	}
	if _, err := c.call("initialize", params); err != nil {
		return err
	}
	c.mu.Lock()
	c.ready = true
	c.mu.Unlock()
	return nil
}

// ListTools fetches and caches the plugin's tools. Calling it again refreshes
// the cache, which is how a reconnect picks up a changed tool set.
func (c *Client) ListTools() ([]Tool, error) {
	raw, err := c.call("tools/list", map[string]any{})
	if err != nil {
		return nil, err
	}
	var payload struct {
		Tools []Tool `json:"tools"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		return nil, fmt.Errorf("%w: tools/list: %v", ErrProtocol, err)
	}
	c.mu.Lock()
	c.tools = payload.Tools
	c.mu.Unlock()
	return payload.Tools, nil
}

// Tools returns the cached tool set without going to the plugin.
func (c *Client) Tools() []Tool {
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]Tool, len(c.tools))
	copy(out, c.tools)
	return out
}

// Ready reports whether the handshake completed.
func (c *Client) Ready() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.ready
}

// CallTool invokes one tool and returns the raw MCP result object.
func (c *Client) CallTool(name string, args json.RawMessage) (json.RawMessage, error) {
	return c.CallToolWithControl(name, args, c.timeout, nil)
}

// CallToolWithControl invokes one tool with an explicit timeout and optional
// cancellation predicate, emitting notifications/cancelled on abort or timeout.
func (c *Client) CallToolWithControl(name string, args json.RawMessage, timeout time.Duration, cancelled func() bool) (json.RawMessage, error) {
	params := map[string]any{"name": name}
	if len(args) > 0 {
		params["arguments"] = args
	}
	return c.callWithControl("tools/call", params, timeout, cancelled)
}

// Close shuts the session down.
func (c *Client) Close() error {
	c.mu.Lock()
	c.ready = false
	c.mu.Unlock()
	return c.transport.Close()
}
