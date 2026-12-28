package egress

import (
	"bytes"
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type networkSSE struct {
	streamClient *http.Client
	postClient   *http.Client
	baseURL      string
	bearer       []byte
	limits       SSELimits
	body         io.ReadCloser
	endpoint     string
	endpointMu   sync.RWMutex
	frames       chan []byte
	errCh        chan error
	closed       chan struct{}
	closeOnce    sync.Once
	exitedAt     atomic.Int64
}

const maxPinnedTransports = 64

type pooledTransportEntry struct {
	transport *http.Transport
	lastUsed  int64
}

var (
	pinnedPoolMu    sync.Mutex
	pinnedPool      = map[string]*pooledTransportEntry{}
	pinnedPoolClock atomic.Int64
)

func pooledPinnedTransport(target string, ips []string, tlsConfig *tls.Config, tlsKey string) (*http.Transport, error) {
	parsed, err := url.Parse(target)
	if err != nil || parsed.Hostname() == "" || len(ips) == 0 {
		return nil, errors.New("egress: invalid pinned target")
	}
	port := parsed.Port()
	if port == "" {
		if parsed.Scheme == "https" {
			port = "443"
		} else {
			port = "80"
		}
	}
	if tlsKey == "" {
		return pinnedTransport(target, ips, maxHTTPTimeout, tlsConfig, false)
	}
	key := parsed.Scheme + "|" + strings.ToLower(parsed.Hostname()) + "|" + port + "|" + strings.Join(ips, ",") + "|" + tlsKey
	tick := pinnedPoolClock.Add(1)

	pinnedPoolMu.Lock()
	if entry, ok := pinnedPool[key]; ok {
		entry.lastUsed = tick
		tr := entry.transport
		pinnedPoolMu.Unlock()
		return tr, nil
	}
	pinnedPoolMu.Unlock()

	ipsCopy := append([]string(nil), ips...)
	tr, err := pinnedTransport(target, ipsCopy, maxHTTPTimeout, tlsConfig, false)
	if err != nil {
		return nil, err
	}
	tr.ForceAttemptHTTP2 = true
	tr.MaxIdleConns = 64
	tr.MaxIdleConnsPerHost = 16
	tr.IdleConnTimeout = 90 * time.Second

	var evicted *http.Transport
	pinnedPoolMu.Lock()
	if existing, ok := pinnedPool[key]; ok {
		existing.lastUsed = tick
		pinnedPoolMu.Unlock()
		tr.CloseIdleConnections()
		return existing.transport, nil
	}
	if len(pinnedPool) >= maxPinnedTransports {
		var oldestKey string
		var oldestTick int64
		for k, v := range pinnedPool {
			if oldestKey == "" || v.lastUsed < oldestTick {
				oldestKey = k
				oldestTick = v.lastUsed
			}
		}
		if oldestKey != "" {
			evicted = pinnedPool[oldestKey].transport
			delete(pinnedPool, oldestKey)
		}
	}
	pinnedPool[key] = &pooledTransportEntry{transport: tr, lastUsed: tick}
	pinnedPoolMu.Unlock()
	if evicted != nil {
		evicted.CloseIdleConnections()
	}
	return tr, nil
}

func pinnedTransport(target string, ips []string, timeout time.Duration, tlsConfig *tls.Config, disableKeepAlives bool) (*http.Transport, error) {
	parsed, err := url.Parse(target)
	if err != nil || parsed.Hostname() == "" || len(ips) == 0 {
		return nil, errors.New("egress: invalid pinned target")
	}
	port := parsed.Port()
	if port == "" {
		if parsed.Scheme == "https" {
			port = "443"
		} else {
			port = "80"
		}
	}
	if tlsConfig == nil {
		tlsConfig = &tls.Config{MinVersion: tls.VersionTLS12, ServerName: parsed.Hostname()}
	}
	dialer := &net.Dialer{Timeout: timeout}
	transport := &http.Transport{
		Proxy:                  nil,
		DisableKeepAlives:      disableKeepAlives,
		ResponseHeaderTimeout:  timeout,
		MaxResponseHeaderBytes: maxHTTPHeaders,
		TLSClientConfig:        tlsConfig,
	}
	transport.DialContext = func(ctx context.Context, network, address string) (net.Conn, error) {
		host, _, err := net.SplitHostPort(address)
		if err != nil || !strings.EqualFold(host, parsed.Hostname()) {
			return nil, errors.New("egress: dial target escaped the authorized host")
		}
		var last error
		for _, ip := range ips {
			conn, dialErr := dialer.DialContext(ctx, network, net.JoinHostPort(ip, port))
			if dialErr == nil {
				return conn, nil
			}
			last = dialErr
		}
		return nil, last
	}
	return transport, nil
}

func newNetworkSSE(request SSERequest, bearer []byte, decision Decision) (*networkSSE, error) {
	timeout := time.Duration(request.TimeoutMS) * time.Millisecond
	transport, err := pinnedTransport(decision.Target, decision.ResolvedIPs, timeout, nil, false)
	if err != nil {
		return nil, err
	}
	postTransport := transport.Clone()
	t := &networkSSE{streamClient: &http.Client{Transport: transport},
		postClient: &http.Client{Transport: postTransport, Timeout: time.Duration(request.Limits.PostTimeoutMS) * time.Millisecond},
		baseURL:    decision.Target, bearer: append([]byte(nil), bearer...), limits: request.Limits,
		frames: make(chan []byte, 16), errCh: make(chan error, 1), closed: make(chan struct{})}
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(request.Limits.ConnectionLifetimeMS)*time.Millisecond)
	req, err := http.NewRequestWithContext(ctx, "GET", decision.Target, nil)
	if err != nil {
		cancel()
		_ = t.Close()
		return nil, err
	}
	req.Header.Set("Accept", "text/event-stream")
	t.auth(req)
	resp, err := t.streamClient.Do(req)
	if err != nil {
		cancel()
		_ = t.Close()
		return nil, fmt.Errorf("SSE connect: %w", err)
	}
	if resp.StatusCode/100 != 2 {
		cancel()
		resp.Body.Close()
		_ = t.Close()
		return nil, fmt.Errorf("SSE connect: HTTP %d", resp.StatusCode)
	}
	t.body = resp.Body
	endpointCh := make(chan string, 1)
	go t.readLoop(cancel, endpointCh)
	timer := time.NewTimer(timeout)
	defer timer.Stop()
	select {
	case endpoint := <-endpointCh:
		t.endpointMu.Lock()
		t.endpoint = endpoint
		t.endpointMu.Unlock()
		return t, nil
	case err := <-t.errCh:
		_ = t.Close()
		return nil, err
	case <-timer.C:
		_ = t.Close()
		return nil, errors.New("no endpoint event before timeout")
	}
}

func (t *networkSSE) auth(req *http.Request) {
	t.endpointMu.RLock()
	if len(t.bearer) != 0 {
		req.Header.Set("Authorization", "Bearer "+string(t.bearer))
	}
	t.endpointMu.RUnlock()
}

func (t *networkSSE) resolveEndpoint(value string) string {
	return sameOriginResolve(t.baseURL, value)
}

func (t *networkSSE) readLoop(cancel context.CancelFunc, endpointCh chan<- string) {
	defer func() {
		cancel()
		close(t.frames)
		t.exitedAt.Store(time.Now().UnixNano())
	}()
	idle := time.AfterFunc(time.Duration(t.limits.IdleTimeoutMS)*time.Millisecond, func() { _ = t.body.Close() })
	defer idle.Stop()
	report := func(err error) {
		select {
		case t.errCh <- fmt.Errorf("SSE stream: %w", err):
		default:
		}
	}
	reader := newSSEReader(t.body, sseFrameLimits{
		MaxLineBytes:       t.limits.MaxLineBytes,
		MaxEventBytes:      t.limits.MaxEventBytes,
		MaxConnectionBytes: t.limits.MaxConnectionBytes,
	}, func(int) {
		idle.Reset(time.Duration(t.limits.IdleTimeoutMS) * time.Millisecond)
	})
	for {
		ev, err := reader.Next()
		if err != nil {
			report(err)
			return
		}
		if ev.Name == "endpoint" {
			resolved := t.resolveEndpoint(strings.TrimSpace(ev.Data))
			if resolved == "" {
				report(errors.New("endpoint must retain the SSE origin"))
				return
			}
			select {
			case endpointCh <- resolved:
			default:
			}
			continue
		}
		select {
		case t.frames <- []byte(ev.Data):
		case <-t.closed:
			return
		}
	}
}

func (t *networkSSE) Send(frame []byte) error {
	t.endpointMu.RLock()
	endpoint := t.endpoint
	t.endpointMu.RUnlock()
	if endpoint == "" {
		return errors.New("no SSE endpoint announced")
	}
	req, err := http.NewRequest("POST", endpoint, bytes.NewReader(frame))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	t.auth(req)
	resp, err := t.postClient.Do(req)
	if err != nil {
		return fmt.Errorf("SSE POST: %w", err)
	}
	drained, drainErr := io.CopyN(io.Discard, resp.Body, t.limits.MaxPostResponseBytes+1)
	closeErr := resp.Body.Close()
	if drained > t.limits.MaxPostResponseBytes {
		return errors.New("SSE POST response byte limit exceeded")
	}
	if drainErr != nil && !errors.Is(drainErr, io.EOF) {
		return drainErr
	}
	if closeErr != nil {
		return closeErr
	}
	if resp.StatusCode/100 != 2 {
		return fmt.Errorf("SSE POST returned HTTP %d", resp.StatusCode)
	}
	return nil
}

func (t *networkSSE) Recv(timeout time.Duration) ([]byte, error) {
	timer := time.NewTimer(timeout)
	defer timer.Stop()
	select {
	case frame, ok := <-t.frames:
		if !ok {
			select {
			case err := <-t.errCh:
				return nil, err
			default:
				return nil, errors.New("SSE stream closed")
			}
		}
		return frame, nil
	case <-timer.C:
		return nil, errors.New("SSE receive timeout")
	}
}

func (t *networkSSE) Close() error {
	t.closeOnce.Do(func() {
		close(t.closed)
		if t.body != nil {
			_ = t.body.Close()
		}
		t.streamClient.CloseIdleConnections()
		t.postClient.CloseIdleConnections()
		t.endpointMu.Lock()
		clear(t.bearer)
		t.bearer = nil
		t.endpointMu.Unlock()
	})
	return nil
}
