package main

import (
	"compress/gzip"
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestGzipMiddlewareCompressesLargeJSONAndSkipsSmallAndSSE(t *testing.T) {
	largeBody := `{"items":["` + strings.Repeat("aimee-data-", 200) + `"]}`
	smallBody := `{"status":"ok"}`

	mux := http.NewServeMux()
	mux.HandleFunc("/large", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_, _ = w.Write([]byte(largeBody))
	})
	mux.HandleFunc("/small", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_, _ = w.Write([]byte(smallBody))
	})
	mux.HandleFunc("/sse", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = w.Write([]byte("data: " + strings.Repeat("x", 2048) + "\n\n"))
		if fl, ok := w.(http.Flusher); ok {
			fl.Flush()
		}
	})
	h := gzipMiddleware(mux)

	// Large JSON with Accept-Encoding: gzip should be compressed.
	req := httptest.NewRequest(http.MethodGet, "/large", nil)
	req.Header.Set("Accept-Encoding", "gzip, deflate")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Header().Get("Content-Encoding") != "gzip" {
		t.Fatalf("expected gzip Content-Encoding, got %q", rec.Header().Get("Content-Encoding"))
	}
	gr, err := gzip.NewReader(rec.Body)
	if err != nil {
		t.Fatalf("gzip reader: %v", err)
	}
	decoded, err := io.ReadAll(gr)
	_ = gr.Close()
	if err != nil || string(decoded) != largeBody {
		t.Fatalf("decoded mismatch: err=%v len=%d", err, len(decoded))
	}

	// Small JSON should stay uncompressed.
	reqSmall := httptest.NewRequest(http.MethodGet, "/small", nil)
	reqSmall.Header.Set("Accept-Encoding", "gzip")
	recSmall := httptest.NewRecorder()
	h.ServeHTTP(recSmall, reqSmall)
	if recSmall.Header().Get("Content-Encoding") != "" {
		t.Fatalf("small response should not be gzipped, got %q", recSmall.Header().Get("Content-Encoding"))
	}
	if recSmall.Body.String() != smallBody {
		t.Fatalf("small body = %q, want %q", recSmall.Body.String(), smallBody)
	}

	// SSE must never be gzipped.
	reqSSE := httptest.NewRequest(http.MethodGet, "/sse", nil)
	reqSSE.Header.Set("Accept-Encoding", "gzip")
	recSSE := httptest.NewRecorder()
	h.ServeHTTP(recSSE, reqSSE)
	if recSSE.Header().Get("Content-Encoding") != "" {
		t.Fatalf("SSE must not be gzipped, got %q", recSSE.Header().Get("Content-Encoding"))
	}
}

func TestHandleSPAServesPreGzippedBody(t *testing.T) {
	raw := []byte("<!doctype html><html><head></head><body>" + strings.Repeat("spa ", 500) + "</body></html>")
	body, etag := buildSPAWithETag(raw, "")
	s := &server{
		spaBody:     body,
		spaBodyGzip: gzipBytes(body),
		spaETag:     etag,
		spaCSP:      contentSecurityPolicy(body),
	}
	req := httptest.NewRequest(http.MethodGet, "/dashboard", nil)
	req.Header.Set("Accept-Encoding", "gzip")
	rec := httptest.NewRecorder()
	s.handleSPA(rec, req)
	if rec.Code != http.StatusOK || rec.Header().Get("Content-Encoding") != "gzip" {
		t.Fatalf("code=%d encoding=%q", rec.Code, rec.Header().Get("Content-Encoding"))
	}
	gr, err := gzip.NewReader(rec.Body)
	if err != nil {
		t.Fatalf("gzip reader: %v", err)
	}
	decoded, _ := io.ReadAll(gr)
	_ = gr.Close()
	if string(decoded) != string(body) {
		t.Fatalf("decoded SPA mismatch")
	}
}

func TestAuthModeResolverDeduplicatesConcurrentRefresh(t *testing.T) {
	var calls atomic.Int32
	r := &authModeResolver{
		fetch: func(ctx context.Context) (string, error) {
			calls.Add(1)
			time.Sleep(25 * time.Millisecond)
			return authModeOIDC, nil
		},
		now: time.Now,
	}
	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			if got := r.Mode(context.Background()); got != authModeOIDC {
				t.Errorf("Mode() = %q, want %q", got, authModeOIDC)
			}
		}()
	}
	wg.Wait()
	if got := calls.Load(); got != 1 {
		t.Fatalf("concurrent Mode() calls triggered %d fetches, want 1", got)
	}
}
