package main

import (
	"bytes"
	"compress/gzip"
	"io"
	"net/http"
	"strings"
	"sync"
)

const gzipMinBytes = 1024

var gzipWriterPool = sync.Pool{
	New: func() any {
		w, _ := gzip.NewWriterLevel(io.Discard, gzip.BestSpeed)
		return w
	},
}

func gzipBytes(src []byte) []byte {
	if len(src) == 0 {
		return nil
	}
	var buf bytes.Buffer
	gw, err := gzip.NewWriterLevel(&buf, gzip.BestCompression)
	if err != nil {
		return nil
	}
	if _, err := gw.Write(src); err != nil {
		_ = gw.Close()
		return nil
	}
	if err := gw.Close(); err != nil {
		return nil
	}
	return buf.Bytes()
}

func acceptsGzip(r *http.Request) bool {
	if r == nil {
		return false
	}
	for _, part := range strings.Split(r.Header.Get("Accept-Encoding"), ",") {
		part = strings.TrimSpace(strings.ToLower(part))
		if part == "gzip" {
			return true
		}
		if strings.HasPrefix(part, "gzip;") {
			if !strings.Contains(part, "q=0") || strings.Contains(part, "q=0.") {
				return true
			}
		}
	}
	return false
}

func isCompressibleContentType(ct string) bool {
	ct = strings.ToLower(strings.TrimSpace(ct))
	if idx := strings.IndexByte(ct, ';'); idx >= 0 {
		ct = strings.TrimSpace(ct[:idx])
	}
	switch ct {
	case "application/json", "text/html", "text/plain", "text/css",
		"application/javascript", "text/javascript", "image/svg+xml":
		return true
	}
	return strings.HasSuffix(ct, "+json")
}

type gzipResponseWriter struct {
	http.ResponseWriter
	status      int
	wroteHeader bool
	decided     bool
	useGzip     bool
	buf         []byte
	gz          *gzip.Writer
}

func (w *gzipResponseWriter) Unwrap() http.ResponseWriter {
	return w.ResponseWriter
}

func (w *gzipResponseWriter) shouldBypass() bool {
	h := w.Header()
	if h.Get("Content-Encoding") != "" {
		return true
	}
	ct := strings.ToLower(h.Get("Content-Type"))
	if strings.HasPrefix(ct, "text/event-stream") {
		return true
	}
	if w.status == http.StatusNoContent || w.status == http.StatusNotModified || (w.status >= 100 && w.status < 200) {
		return true
	}
	return false
}

func (w *gzipResponseWriter) WriteHeader(code int) {
	if w.wroteHeader {
		return
	}
	w.status = code
	w.wroteHeader = true
	if w.shouldBypass() {
		w.decided = true
		w.ResponseWriter.WriteHeader(code)
	}
}

func (w *gzipResponseWriter) startPassthrough() {
	if w.decided {
		return
	}
	w.decided = true
	w.useGzip = false
	if w.wroteHeader {
		w.ResponseWriter.WriteHeader(w.status)
	}
	if len(w.buf) > 0 {
		_, _ = w.ResponseWriter.Write(w.buf)
		w.buf = nil
	}
}

func (w *gzipResponseWriter) startGzip() {
	w.decided = true
	w.useGzip = true
	h := w.Header()
	h.Del("Content-Length")
	h.Set("Content-Encoding", "gzip")
	if !strings.Contains(strings.ToLower(h.Get("Vary")), "accept-encoding") {
		h.Add("Vary", "Accept-Encoding")
	}
	if w.wroteHeader {
		w.ResponseWriter.WriteHeader(w.status)
	}
	gz := gzipWriterPool.Get().(*gzip.Writer)
	gz.Reset(w.ResponseWriter)
	w.gz = gz
	if len(w.buf) > 0 {
		_, _ = w.gz.Write(w.buf)
		w.buf = nil
	}
}

func (w *gzipResponseWriter) Write(p []byte) (int, error) {
	if !w.wroteHeader {
		w.status = http.StatusOK
		w.wroteHeader = true
	}
	if !w.decided {
		if w.shouldBypass() {
			w.startPassthrough()
			return w.ResponseWriter.Write(p)
		}
		ct := w.Header().Get("Content-Type")
		if ct == "" {
			sample := p
			if len(w.buf) > 0 {
				sample = append(append([]byte(nil), w.buf...), p...)
			}
			ct = http.DetectContentType(sample)
			w.Header().Set("Content-Type", ct)
		}
		if !isCompressibleContentType(ct) {
			w.startPassthrough()
			return w.ResponseWriter.Write(p)
		}
		if len(w.buf)+len(p) < gzipMinBytes {
			w.buf = append(w.buf, p...)
			return len(p), nil
		}
		w.startGzip()
	}
	if w.useGzip {
		return w.gz.Write(p)
	}
	return w.ResponseWriter.Write(p)
}

func (w *gzipResponseWriter) Flush() {
	if !w.decided {
		w.startPassthrough()
	}
	if w.gz != nil {
		_ = w.gz.Flush()
	}
	if fl, ok := w.ResponseWriter.(http.Flusher); ok {
		fl.Flush()
	}
}

func (w *gzipResponseWriter) close() {
	if !w.decided {
		w.startPassthrough()
	}
	if w.gz != nil {
		_ = w.gz.Close()
		w.gz.Reset(io.Discard)
		gzipWriterPool.Put(w.gz)
		w.gz = nil
	}
}

func gzipMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodHead || !acceptsGzip(r) ||
			strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
			next.ServeHTTP(w, r)
			return
		}
		gw := &gzipResponseWriter{ResponseWriter: w}
		defer gw.close()
		next.ServeHTTP(gw, r)
	})
}
