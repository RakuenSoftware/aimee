package egress

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

// ForwardIdentity binds every server-to-KB streaming request to actor,
// organization, request, and policy identity so no hop can drop or mix tenants.
type ForwardIdentity struct {
	ActorID     string
	OrgID       string
	RequestID   string
	PolicyRev   string
	AuditCorrID string
}

// ForwardAuditEvent records hop-correlated forwarding outcomes.
type ForwardAuditEvent struct {
	RequestID     string
	AuditCorrID   string
	OrgID         string
	ActorID       string
	PolicyRev     string
	StatusCode    int
	BytesStreamed int64
	Partial       bool
	Err           string
}

var (
	ErrDirectEgressBypass     = errors.New("egress: direct upstream bypass forbidden; must target configured KB authority")
	ErrMissingForwardIdentity = errors.New("egress: actor, organization, request, and policy identity are required")
	ErrTenantIdentityDrift    = errors.New("egress: upstream response organization header drifted from request identity")
)

// KBStreamForwarder forwards admitted server LLM requests to the configured KB
// egress authority and streams provider chunks end-to-end without whole-response
// buffering, propagating deadlines, cancellation, backpressure, and audit identity.
type KBStreamForwarder struct {
	kbAuthority *url.URL
	client      *http.Client
	maxRetries  int // pre-first-byte retries only; never retry mid-stream

	mu       sync.Mutex
	auditLog []ForwardAuditEvent
}

func NewKBStreamForwarder(kbAuthorityURL string, client *http.Client, maxPreFirstByteRetries int) (*KBStreamForwarder, error) {
	u, err := url.Parse(strings.TrimRight(strings.TrimSpace(kbAuthorityURL), "/"))
	if err != nil || u.Scheme == "" || u.Host == "" {
		return nil, fmt.Errorf("egress: invalid KB authority URL %q", kbAuthorityURL)
	}
	if client == nil {
		client = &http.Client{}
	}
	if maxPreFirstByteRetries < 0 {
		maxPreFirstByteRetries = 0
	}
	return &KBStreamForwarder{
		kbAuthority: u,
		client:      client,
		maxRetries:  maxPreFirstByteRetries,
	}, nil
}

func validateForwardIdentity(id ForwardIdentity) error {
	if strings.TrimSpace(id.ActorID) == "" ||
		strings.TrimSpace(id.OrgID) == "" ||
		strings.TrimSpace(id.RequestID) == "" ||
		strings.TrimSpace(id.PolicyRev) == "" {
		return ErrMissingForwardIdentity
	}
	return nil
}

// ValidateTargetURL ensures no caller can bypass the KB egress authority to
// contact an external provider directly.
func (f *KBStreamForwarder) ValidateTargetURL(rawTarget string) (*url.URL, error) {
	u, err := url.Parse(strings.TrimSpace(rawTarget))
	if err != nil || u.Scheme == "" || u.Host == "" {
		return nil, ErrDirectEgressBypass
	}
	if !strings.EqualFold(u.Scheme, f.kbAuthority.Scheme) || !strings.EqualFold(u.Host, f.kbAuthority.Host) {
		return nil, fmt.Errorf("%w: target host %q != authority %q", ErrDirectEgressBypass, u.Host, f.kbAuthority.Host)
	}
	return u, nil
}

// ForwardStream forwards `body` to `targetURL` (which must match the KB
// authority) and copies upstream response chunks directly to `w`, flushing
// after every read so no whole-response buffering occurs.
func (f *KBStreamForwarder) ForwardStream(
	ctx context.Context,
	targetURL string,
	id ForwardIdentity,
	body []byte,
	w http.ResponseWriter,
) (int64, error) {
	if err := validateForwardIdentity(id); err != nil {
		f.recordAudit(ForwardAuditEvent{RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, Err: err.Error()})
		return 0, err
	}
	if _, err := f.ValidateTargetURL(targetURL); err != nil {
		f.recordAudit(ForwardAuditEvent{
			RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
			ActorID: id.ActorID, PolicyRev: id.PolicyRev, Err: err.Error(),
		})
		return 0, err
	}

	var resp *http.Response
	var lastErr error
	for attempt := 0; attempt <= f.maxRetries; attempt++ {
		if attempt > 0 {
			select {
			case <-ctx.Done():
				return 0, ctx.Err()
			case <-time.After(5 * time.Millisecond):
			}
		}
		req, err := http.NewRequestWithContext(ctx, http.MethodPost, targetURL, bytes.NewReader(body))
		if err != nil {
			lastErr = err
			break
		}
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("X-Aimee-Actor-ID", id.ActorID)
		req.Header.Set("X-Aimee-Org-ID", id.OrgID)
		req.Header.Set("X-Aimee-Request-ID", id.RequestID)
		req.Header.Set("X-Aimee-Policy-Rev", id.PolicyRev)
		if id.AuditCorrID != "" {
			req.Header.Set("X-Aimee-Audit-Correlation", id.AuditCorrID)
		}
		r, err := f.client.Do(req)
		if err != nil {
			lastErr = err
			if ctx.Err() != nil {
				break
			}
			continue
		}
		if r.StatusCode >= 500 && attempt < f.maxRetries {
			_ = r.Body.Close()
			lastErr = fmt.Errorf("upstream HTTP %d", r.StatusCode)
			continue
		}
		resp = r
		lastErr = nil
		break
	}
	if lastErr != nil {
		f.recordAudit(ForwardAuditEvent{
			RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
			ActorID: id.ActorID, PolicyRev: id.PolicyRev, Err: lastErr.Error(),
		})
		return 0, lastErr
	}
	defer func() { _ = resp.Body.Close() }()

	// Verify response org header if echoed back so cross-tenant mixups fail closed.
	if respOrg := resp.Header.Get("X-Aimee-Org-ID"); respOrg != "" && respOrg != id.OrgID {
		f.recordAudit(ForwardAuditEvent{
			RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
			ActorID: id.ActorID, PolicyRev: id.PolicyRev, StatusCode: resp.StatusCode,
			Err: ErrTenantIdentityDrift.Error(),
		})
		return 0, ErrTenantIdentityDrift
	}

	if ct := resp.Header.Get("Content-Type"); ct != "" {
		w.Header().Set("Content-Type", ct)
	}
	w.Header().Set("X-Aimee-Request-ID", id.RequestID)
	w.Header().Set("X-Aimee-Policy-Rev", id.PolicyRev)
	w.WriteHeader(resp.StatusCode)

	flusher, canFlush := w.(http.Flusher)
	if canFlush {
		flusher.Flush()
	}

	buf := make([]byte, 4096)
	var total int64
	for {
		if err := ctx.Err(); err != nil {
			f.recordAudit(ForwardAuditEvent{
				RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
				ActorID: id.ActorID, PolicyRev: id.PolicyRev, StatusCode: resp.StatusCode,
				BytesStreamed: total, Partial: true, Err: err.Error(),
			})
			return total, err
		}
		n, rerr := resp.Body.Read(buf)
		if n > 0 {
			wn, werr := w.Write(buf[:n])
			total += int64(wn)
			if canFlush {
				flusher.Flush()
			}
			if werr != nil {
				f.recordAudit(ForwardAuditEvent{
					RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
					ActorID: id.ActorID, PolicyRev: id.PolicyRev, StatusCode: resp.StatusCode,
					BytesStreamed: total, Partial: true, Err: werr.Error(),
				})
				return total, werr
			}
		}
		if rerr != nil {
			if errors.Is(rerr, io.EOF) {
				break
			}
			f.recordAudit(ForwardAuditEvent{
				RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
				ActorID: id.ActorID, PolicyRev: id.PolicyRev, StatusCode: resp.StatusCode,
				BytesStreamed: total, Partial: true, Err: rerr.Error(),
			})
			return total, rerr
		}
	}

	f.recordAudit(ForwardAuditEvent{
		RequestID: id.RequestID, AuditCorrID: id.AuditCorrID, OrgID: id.OrgID,
		ActorID: id.ActorID, PolicyRev: id.PolicyRev, StatusCode: resp.StatusCode,
		BytesStreamed: total, Partial: false,
	})
	return total, nil
}

func (f *KBStreamForwarder) recordAudit(ev ForwardAuditEvent) {
	f.mu.Lock()
	f.auditLog = append(f.auditLog, ev)
	f.mu.Unlock()
}

func (f *KBStreamForwarder) AuditEvents() []ForwardAuditEvent {
	f.mu.Lock()
	defer f.mu.Unlock()
	out := make([]ForwardAuditEvent, len(f.auditLog))
	copy(out, f.auditLog)
	return out
}
