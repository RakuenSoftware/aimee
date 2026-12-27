package egress

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

type SSELimits struct {
	MaxLineBytes         int   `json:"max_line_bytes"`
	MaxEventBytes        int   `json:"max_event_bytes"`
	MaxPostResponseBytes int64 `json:"max_post_response_bytes"`
	MaxConnectionBytes   int64 `json:"max_connection_bytes"`
	IdleTimeoutMS        int64 `json:"idle_timeout_ms"`
	ConnectionLifetimeMS int64 `json:"connection_lifetime_ms"`
	PostTimeoutMS        int64 `json:"post_timeout_ms"`
}

func DefaultSSELimits() SSELimits {
	return SSELimits{MaxLineBytes: 64 << 10, MaxEventBytes: 1 << 20,
		MaxPostResponseBytes: 64 << 10, MaxConnectionBytes: 256 << 20,
		IdleTimeoutMS: (2 * time.Minute).Milliseconds(), ConnectionLifetimeMS: (24 * time.Hour).Milliseconds(),
		PostTimeoutMS: (30 * time.Second).Milliseconds()}
}

type SSERequest struct {
	URL              string    `json:"url"`
	CredentialHandle string    `json:"credential_handle,omitempty"`
	TimeoutMS        int64     `json:"timeout_ms"`
	Limits           SSELimits `json:"limits"`
}

type SSEStream interface {
	Send([]byte) error
	Recv(time.Duration) ([]byte, error)
	Close() error
}

type Streamer interface {
	OpenSSE(context.Context, uint64, SSERequest) (SSEStream, error)
}

const (
	maxSSEStreams     = 256
	sseExitGraceDelay = 30 * time.Second
)

type streamKey struct {
	principal uint32
	handle    uint64
}

type streamService struct {
	policy      policy
	credentials credentialResolver
	mu          sync.Mutex
	streams     map[streamKey]*networkSSE
	next        atomic.Uint64
}

func newStreamService(policy policy, credentials credentialResolver) *streamService {
	return &streamService{policy: policy, credentials: credentials, streams: make(map[streamKey]*networkSSE)}
}

func (s *streamService) reapExpiredLocked(now time.Time) []*networkSSE {
	var expired []*networkSSE
	for k, st := range s.streams {
		exitedAt := st.exitedAt.Load()
		if exitedAt != 0 && now.Sub(time.Unix(0, exitedAt)) >= sseExitGraceDelay {
			delete(s.streams, k)
			expired = append(expired, st)
		}
	}
	return expired
}

type streamOpenReply struct {
	Handle uint64 `json:"handle"`
}
type streamCommand struct {
	Handle    uint64 `json:"handle"`
	Frame     []byte `json:"frame,omitempty"`
	TimeoutMS int64  `json:"timeout_ms,omitempty"`
}
type streamRecvReply struct {
	Frame []byte `json:"frame,omitempty"`
	Error string `json:"error,omitempty"`
}

func (s *streamService) handle(invocation ring.ModuleInvocation, body []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	if invocation.StageID == StageSSEOpen {
		var request SSERequest
		if json.Unmarshal(body, &request) != nil || !validSSERequest(request) {
			return nil, ring.ModuleStatusInvalidRequest
		}
		s.mu.Lock()
		expired := s.reapExpiredLocked(time.Now())
		full := len(s.streams) >= maxSSEStreams
		s.mu.Unlock()
		for _, st := range expired {
			_ = st.Close()
		}
		if full {
			encoded, _ := json.Marshal(streamRecvReply{Error: "egress: SSE stream limit reached"})
			return encoded, ring.ModuleStatusOK
		}
		stream, err := s.open(invocation, request)
		if err != nil {
			encoded, _ := json.Marshal(streamRecvReply{Error: err.Error()})
			return encoded, ring.ModuleStatusOK
		}
		handle := s.next.Add(1)
		if handle == 0 {
			handle = s.next.Add(1)
		}
		key := streamKey{invocation.PrincipalRef, handle}
		s.mu.Lock()
		expired = s.reapExpiredLocked(time.Now())
		if len(s.streams) >= maxSSEStreams {
			s.mu.Unlock()
			for _, st := range expired {
				_ = st.Close()
			}
			_ = stream.Close()
			encoded, _ := json.Marshal(streamRecvReply{Error: "egress: SSE stream limit reached"})
			return encoded, ring.ModuleStatusOK
		}
		s.streams[key] = stream
		s.mu.Unlock()
		for _, st := range expired {
			_ = st.Close()
		}
		encoded, _ := json.Marshal(streamOpenReply{Handle: handle})
		return encoded, ring.ModuleStatusOK
	}
	var command streamCommand
	if json.Unmarshal(body, &command) != nil || command.Handle == 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	key := streamKey{invocation.PrincipalRef, command.Handle}
	s.mu.Lock()
	stream := s.streams[key]
	if invocation.StageID == StageSSEClose && stream != nil {
		delete(s.streams, key)
	}
	s.mu.Unlock()
	if stream == nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	switch invocation.StageID {
	case StageSSESend:
		if len(command.Frame) == 0 || len(command.Frame) > stream.limits.MaxEventBytes {
			return nil, ring.ModuleStatusInvalidRequest
		}
		if err := stream.Send(command.Frame); err != nil {
			encoded, _ := json.Marshal(streamRecvReply{Error: err.Error()})
			return encoded, ring.ModuleStatusOK
		}
		return []byte(`{}`), ring.ModuleStatusOK
	case StageSSERecv:
		timeout := time.Duration(command.TimeoutMS) * time.Millisecond
		if timeout <= 0 || timeout > maxHTTPTimeout {
			return nil, ring.ModuleStatusInvalidRequest
		}
		frame, err := stream.Recv(timeout)
		reply := streamRecvReply{Frame: frame}
		if err != nil {
			reply.Error = err.Error()
		}
		encoded, _ := json.Marshal(reply)
		return encoded, ring.ModuleStatusOK
	case StageSSEClose:
		_ = stream.Close()
		return []byte(`{}`), ring.ModuleStatusOK
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
}

func validSSERequest(request SSERequest) bool {
	l := request.Limits
	return request.URL != "" && validCredentialHandle(request.CredentialHandle) &&
		request.TimeoutMS > 0 && request.TimeoutMS <= maxHTTPTimeout.Milliseconds() &&
		l.MaxLineBytes > 0 && l.MaxLineBytes <= 1<<20 && l.MaxEventBytes > 0 && l.MaxEventBytes <= 4<<20 &&
		l.MaxPostResponseBytes > 0 && l.MaxPostResponseBytes <= 1<<20 &&
		l.MaxConnectionBytes > 0 && l.MaxConnectionBytes <= 1<<30 &&
		l.IdleTimeoutMS > 0 && l.ConnectionLifetimeMS > 0 && l.PostTimeoutMS > 0 &&
		l.PostTimeoutMS <= maxHTTPTimeout.Milliseconds()
}

func validCredentialHandle(handle string) bool {
	if handle == "" {
		return true
	}
	if len(handle) <= len("mcp:") || len(handle) > 32 || !strings.HasPrefix(handle, "mcp:") {
		return false
	}
	for _, char := range handle[len("mcp:"):] {
		if char < '0' || char > '9' {
			return false
		}
	}
	return true
}

func (s *streamService) open(invocation ring.ModuleInvocation, request SSERequest) (*networkSSE, error) {
	var bearer []byte
	if request.CredentialHandle != "" {
		if s.credentials == nil {
			return nil, errors.New("egress: credential handle is unavailable")
		}
		var err error
		ctx, release := busclient.InvocationContext(context.Background(), invocation.Remaining(10*time.Second), 25*time.Millisecond, invocation.Cancelled)
		defer release()
		bearer, err = s.credentials.Resolve(ctx, invocation.PrincipalRef, request.CredentialHandle)
		if err != nil {
			return nil, errors.New("egress: credential handle is unavailable")
		}
	}
	credential := len(bearer) != 0
	decision := s.policy.decide(invocation, Request{TargetURL: request.URL, Purpose: "mcp_sse", Method: "GET",
		RequestSHA256: RequestDigest("GET", request.URL, nil, credential), CredentialPresent: credential})
	if !decision.Allowed {
		return nil, errors.New("egress denied: " + decision.Reason)
	}
	stream, err := newNetworkSSE(request, bearer, decision)
	clear(bearer)
	return stream, err
}

type busSSE struct {
	client          *BusAuthorizer
	handle, traceID uint64
	closeOnce       sync.Once
}

func (a *BusAuthorizer) OpenSSE(ctx context.Context, traceID uint64, request SSERequest) (SSEStream, error) {
	if a == nil || a.caller == nil {
		return nil, errors.New("egress: streaming service is not configured")
	}
	body, err := json.Marshal(request)
	if err != nil {
		return nil, err
	}
	timeout := time.Duration(request.TimeoutMS) * time.Millisecond
	reply, err := a.caller.Call(ctx, EventSSEOpen, StageSSEOpen, traceID, timeout+2*time.Second, body)
	if err != nil {
		return nil, fmt.Errorf("egress SSE open: %w", err)
	}
	var opened streamOpenReply
	var failed streamRecvReply
	if json.Unmarshal(reply, &opened) != nil || opened.Handle == 0 {
		_ = json.Unmarshal(reply, &failed)
		if failed.Error != "" {
			return nil, errors.New(failed.Error)
		}
		return nil, errors.New("egress SSE open returned an invalid handle")
	}
	return &busSSE{client: a, handle: opened.Handle, traceID: traceID}, nil
}

func (s *busSSE) call(stage, event uint32, command streamCommand, timeout time.Duration) (streamRecvReply, error) {
	body, _ := json.Marshal(command)
	reply, err := s.client.caller.Call(context.Background(), event, stage, s.traceID, timeout+2*time.Second, body)
	if err != nil {
		return streamRecvReply{}, err
	}
	var decoded streamRecvReply
	if json.Unmarshal(reply, &decoded) != nil {
		return decoded, errors.New("egress SSE returned an invalid response")
	}
	if decoded.Error != "" {
		return decoded, errors.New(decoded.Error)
	}
	return decoded, nil
}

func (s *busSSE) Send(frame []byte) error {
	_, err := s.call(StageSSESend, EventSSESend, streamCommand{Handle: s.handle, Frame: frame}, 30*time.Second)
	return err
}
func (s *busSSE) Recv(timeout time.Duration) ([]byte, error) {
	reply, err := s.call(StageSSERecv, EventSSERecv, streamCommand{Handle: s.handle, TimeoutMS: timeout.Milliseconds()}, timeout)
	return reply.Frame, err
}
func (s *busSSE) Close() error {
	var err error
	s.closeOnce.Do(func() { _, err = s.call(StageSSEClose, EventSSEClose, streamCommand{Handle: s.handle}, 5*time.Second) })
	return err
}
