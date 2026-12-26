// Package busclient attaches a request-only ring client and wraps it in a
// concurrent module caller with ordered teardown.
package busclient

import (
	"context"
	"fmt"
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
