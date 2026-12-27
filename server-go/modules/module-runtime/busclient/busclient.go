// Package busclient attaches a request-only ring client and wraps it in a
// concurrent module caller with ordered teardown.
package busclient

import (
	"context"
	"fmt"
	"sync"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Connect attaches a request-only ring client and creates a concurrent module
// caller over it. Callers must invoke the returned close function to stop the
// poll goroutine before detaching the shared ring region.
func Connect(ctx context.Context, socket string, principalClass, principalRef uint32) (*ring.ConcurrentModuleCaller, func(), error) {
	client, err := ring.ConnectClient(ctx, socket, principalClass, principalRef)
	if err != nil {
		return nil, nil, err
	}
	caller, err := ring.NewConcurrentModuleCaller(ctx, client)
	if err != nil {
		client.Detach()
		return nil, nil, err
	}
	return caller, func() {
		caller.CloseAndWait()
		client.Detach()
	}, nil
}

// ConnectWithRetry retries Connect until it succeeds, ctx is cancelled, or
// within elapses. Used by sidecars that may boot alongside the bus supervisor.
func ConnectWithRetry(ctx context.Context, socket string, principalClass, principalRef uint32, within, interval time.Duration) (*ring.ConcurrentModuleCaller, func(), error) {
	if interval <= 0 {
		interval = 250 * time.Millisecond
	}
	deadline := time.Now().Add(within)
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	var last error
	for {
		caller, closeFn, err := Connect(ctx, socket, principalClass, principalRef)
		if err == nil {
			return caller, closeFn, nil
		}
		last = err
		if time.Now().After(deadline) {
			return nil, nil, fmt.Errorf("after %s: %w", within, last)
		}
		select {
		case <-ctx.Done():
			return nil, nil, ctx.Err()
		case <-ticker.C:
		}
	}
}

// InvocationContext bridges an atomic bus cancellation predicate into a
// context.Context. If timeout > 0 the context carries that deadline; otherwise
// it is cancel-only. Callers must invoke the returned release function, which
// cancels the context and stops any active cancellation poller before returning.
func InvocationContext(parent context.Context, timeout, pollInterval time.Duration, cancelled func() bool) (context.Context, func()) {
	if parent == nil {
		parent = context.Background()
	}
	var (
		ctx    context.Context
		cancel context.CancelFunc
	)
	if timeout > 0 {
		ctx, cancel = context.WithTimeout(parent, timeout)
	} else {
		ctx, cancel = context.WithCancel(parent)
	}
	if cancelled == nil {
		return ctx, cancel
	}
	if cancelled() {
		cancel()
		return ctx, cancel
	}
	if pollInterval <= 0 {
		pollInterval = 25 * time.Millisecond
	}
	// Schedule a lazy single-shot timer instead of spawning a goroutine and
	// ticker up front so RPCs finishing under pollInterval allocate neither.
	var (
		mu      sync.Mutex
		stopped bool
		timer   *time.Timer
	)
	var poll func()
	poll = func() {
		mu.Lock()
		defer mu.Unlock()
		if stopped || ctx.Err() != nil {
			return
		}
		if cancelled() {
			cancel()
			return
		}
		timer.Reset(pollInterval)
	}
	mu.Lock()
	timer = time.AfterFunc(pollInterval, poll)
	mu.Unlock()
	return ctx, func() {
		mu.Lock()
		stopped = true
		timer.Stop()
		mu.Unlock()
		cancel()
	}
}
