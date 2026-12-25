package webcommon

import (
	"sync"
	"time"
)

// FailureLimiter is a per-key in-memory failure rate limiter: after maxFailures
// within window, further attempts for that key are blocked until the window
// elapses.
type FailureLimiter struct {
	mu          sync.Mutex
	failures    map[string]*failCount
	maxFailures int
	window      time.Duration
}

type failCount struct {
	n     int
	first time.Time
}

// NewFailureLimiter returns a FailureLimiter that blocks a key once maxFailures
// failures occur inside window.
func NewFailureLimiter(maxFailures int, window time.Duration) *FailureLimiter {
	return &FailureLimiter{
		failures:    map[string]*failCount{},
		maxFailures: maxFailures,
		window:      window,
	}
}

// Allow reports whether key is currently below the failure threshold.
func (rl *FailureLimiter) Allow(key string) bool {
	rl.mu.Lock()
	defer rl.mu.Unlock()
	fc := rl.failures[key]
	if fc == nil {
		return true
	}
	if time.Since(fc.first) > rl.window {
		delete(rl.failures, key)
		return true
	}
	return fc.n < rl.maxFailures
}

// Fail records one failed attempt for key.
func (rl *FailureLimiter) Fail(key string) {
	rl.mu.Lock()
	defer rl.mu.Unlock()
	fc := rl.failures[key]
	if fc == nil || time.Since(fc.first) > rl.window {
		rl.failures[key] = &failCount{n: 1, first: time.Now()}
		return
	}
	fc.n++
}

// Reset clears failure tracking for key after a successful attempt.
func (rl *FailureLimiter) Reset(key string) {
	rl.mu.Lock()
	defer rl.mu.Unlock()
	delete(rl.failures, key)
}
