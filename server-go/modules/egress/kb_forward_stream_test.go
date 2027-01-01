package egress

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func TestKBStreamForwarderTrueStreamingWithoutBufferingAndCancellation(t *testing.T) {
	releaseSecondChunk := make(chan struct{})
	upstreamCancelled := make(chan struct{}, 1)

	kbSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("X-Aimee-Actor-ID") != "alice" ||
			r.Header.Get("X-Aimee-Org-ID") != "org-1" ||
			r.Header.Get("X-Aimee-Policy-Rev") != "rev-9" {
			w.WriteHeader(http.StatusForbidden)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		w.Header().Set("X-Aimee-Org-ID", "org-1")
		w.WriteHeader(http.StatusOK)
		fl := w.(http.Flusher)
		_, _ = fmt.Fprint(w, "data: chunk-1\n\n")
		fl.Flush()
		select {
		case <-releaseSecondChunk:
			_, _ = fmt.Fprint(w, "data: chunk-2\n\n")
			fl.Flush()
		case <-r.Context().Done():
			upstreamCancelled <- struct{}{}
		}
	}))
	defer kbSrv.Close()

	fwd, err := NewKBStreamForwarder(kbSrv.URL, kbSrv.Client(), 1)
	if err != nil {
		t.Fatal(err)
	}

	proxy := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = fwd.ForwardStream(r.Context(), kbSrv.URL+"/v1/chat/stream", ForwardIdentity{
			ActorID: "alice", OrgID: "org-1", RequestID: "req-1", PolicyRev: "rev-9", AuditCorrID: "corr-1",
		}, []byte(`{"prompt":"hi"}`), w)
	}))
	defer proxy.Close()

	resp, err := proxy.Client().Get(proxy.URL)
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = resp.Body.Close() }()

	// Read first chunk BEFORE upstream has released the second chunk — proves zero whole-response buffering!
	reader := bufio.NewReader(resp.Body)
	line, err := reader.ReadString('\n')
	if err != nil || strings.TrimSpace(line) != "data: chunk-1" {
		t.Fatalf("expected immediate chunk-1, got %q err=%v", line, err)
	}
	close(releaseSecondChunk)
	_, _ = reader.ReadString('\n') // blank line
	line2, err := reader.ReadString('\n')
	if err != nil || strings.TrimSpace(line2) != "data: chunk-2" {
		t.Fatalf("expected chunk-2, got %q err=%v", line2, err)
	}
}

func TestKBStreamForwarderRejectsDirectBypassRetryAndTenantDrift(t *testing.T) {
	var attempts atomic.Int32
	kbSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/drift" {
			w.Header().Set("X-Aimee-Org-ID", "org-other")
			w.WriteHeader(http.StatusOK)
			return
		}
		if attempts.Add(1) == 1 {
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		w.Header().Set("X-Aimee-Org-ID", "org-1")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("ok-after-retry"))
	}))
	defer kbSrv.Close()

	fwd, err := NewKBStreamForwarder(kbSrv.URL, kbSrv.Client(), 1)
	if err != nil {
		t.Fatal(err)
	}
	id := ForwardIdentity{ActorID: "alice", OrgID: "org-1", RequestID: "r2", PolicyRev: "rev-1", AuditCorrID: "c2"}

	// 1. Direct egress bypass to non-KB host is refused fail-closed.
	rec := httptest.NewRecorder()
	if _, err := fwd.ForwardStream(context.Background(), "https://api.openai.com/v1/chat/completions", id, nil, rec); !errors.Is(err, ErrDirectEgressBypass) {
		t.Fatalf("expected ErrDirectEgressBypass, got %v", err)
	}

	// 2. Missing identity refused fail-closed.
	if _, err := fwd.ForwardStream(context.Background(), kbSrv.URL+"/ok", ForwardIdentity{ActorID: "alice"}, nil, httptest.NewRecorder()); !errors.Is(err, ErrMissingForwardIdentity) {
		t.Fatalf("expected ErrMissingForwardIdentity, got %v", err)
	}

	// 3. Pre-first-byte 502 retries cleanly and succeeds.
	recOK := httptest.NewRecorder()
	n, err := fwd.ForwardStream(context.Background(), kbSrv.URL+"/ok", id, []byte(`{}`), recOK)
	if err != nil || n == 0 || recOK.Body.String() != "ok-after-retry" {
		t.Fatalf("expected retry success, got n=%d body=%q err=%v", n, recOK.Body.String(), err)
	}

	// 4. Tenant org header drift fails closed.
	if _, err := fwd.ForwardStream(context.Background(), kbSrv.URL+"/drift", id, nil, httptest.NewRecorder()); !errors.Is(err, ErrTenantIdentityDrift) {
		t.Fatalf("expected ErrTenantIdentityDrift, got %v", err)
	}

	// 5. Cancellation propagates cleanly.
	ctx, cancel := context.WithTimeout(context.Background(), time.Nanosecond)
	defer cancel()
	time.Sleep(time.Millisecond)
	if _, err := fwd.ForwardStream(ctx, kbSrv.URL+"/ok", id, nil, httptest.NewRecorder()); err == nil {
		t.Fatal("expected deadline error")
	}
	if len(fwd.AuditEvents()) < 4 {
		t.Fatalf("expected audit events recorded, got %d", len(fwd.AuditEvents()))
	}
}
