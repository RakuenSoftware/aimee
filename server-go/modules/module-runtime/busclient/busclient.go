// Package busclient attaches a request-only ring client and wraps it in a
// concurrent module caller with ordered teardown.
package busclient

import (
	"context"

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
