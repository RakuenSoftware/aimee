package main

import (
	"context"
	"errors"
	"log"
	"os"
	"path/filepath"

	aimeecontract "github.com/RakuenSoftware/aimee/server-go/aimee"
	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
	"github.com/RakuenSoftware/aimee/server-go/modules/economizer"
	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
	"github.com/RakuenSoftware/aimee/server-go/modules/roundtable"
	"github.com/RakuenSoftware/aimee/server-go/modules/roundtable/panel"
)

// roundtableReviewer assembles the review capability from this process's own
// environment: the saved roundtables on disk, and the delegate bus stage it
// seats them over. Both are required -- a review with no configured panel,
// or with no way to reach an agent, is not a degraded review but no review.
const roundtableDelegatePrincipalRef uint32 = 65

// economizerStorePrincipalRef is the economizer's OUTBOUND identity. A module's
// serving grant requests nothing, so reaching another module's stage needs a
// second principal that is granted exactly that request and nothing else.
const economizerStorePrincipalRef uint32 = 66

// economizerStore seats the economizer's reducer state on DB1.
//
// A failure here is not fatal to the module. Reducer state makes the NEXT turn
// cheaper, so a module that cannot reach the store still reduces -- it just
// never warms up. Refusing to serve would turn a lost optimization into a lost
// feature, so this returns a nil store and lets the caller carry on.
func economizerStore(ctx context.Context, moduleBusSocket string) economizer.StateStore {
	if ctx == nil || moduleBusSocket == "" {
		return nil
	}
	caller, cleanup, err := busclient.Connect(ctx, moduleBusSocket, 1, economizerStorePrincipalRef)
	if err != nil {
		return nil
	}
	store, err := aimeecontract.NewClient(caller, 0)
	if err != nil {
		cleanup()
		return nil
	}
	context.AfterFunc(ctx, cleanup)
	return store
}

// moduleEgress attaches a second, request-only identity for outbound transport.
// Serving rights never imply calling rights, so the module's serving principal
// is deliberately not reused here.
func moduleEgress(ctx context.Context, moduleBusSocket string, principalRef uint32) egress.Client {
	if ctx == nil || moduleBusSocket == "" || principalRef == 0 {
		return nil
	}
	caller, cleanup, err := busclient.Connect(ctx, moduleBusSocket, 1, principalRef)
	if err != nil {
		log.Printf("egress: could not attach outbound principal %d: %v", principalRef, err)
		return nil
	}
	transport, err := egress.NewBusAuthorizer(caller)
	if err != nil {
		cleanup()
		return nil
	}
	context.AfterFunc(ctx, cleanup)
	return transport
}

func roundtableReviewer(ctx context.Context, moduleBusSocket string) (*roundtable.PanelReviewer, error) {
	home := os.Getenv("AIMEE_HOME")
	if home == "" {
		return nil, errors.New("AIMEE_HOME is unset")
	}
	if ctx == nil || moduleBusSocket == "" {
		return nil, errors.New("no module bus is configured")
	}
	presets, err := panel.NewStore(filepath.Join(home, "roundtables"))
	if err != nil {
		return nil, err
	}
	caller, cleanup, err := busclient.Connect(ctx, moduleBusSocket, 1, roundtableDelegatePrincipalRef)
	if err != nil {
		return nil, err
	}
	client, err := delegatecontract.NewBusClient(caller, 0)
	if err != nil {
		cleanup()
		return nil, err
	}
	reviewer, err := roundtable.NewPanelReviewer(presets, roundtable.NewBusDelegates(client),
		moduleEgress(ctx, moduleBusSocket, egress.RoundtableClientRef))
	if err != nil {
		cleanup()
		return nil, err
	}
	context.AfterFunc(ctx, cleanup)
	return reviewer, nil
}

// sandboxHome resolves the learned store's root the same way the WFE resolves
// its own: AIMEE_HOME, else the per-user config directory.
func sandboxHome() string {
	if home := os.Getenv("AIMEE_HOME"); home != "" {
		return home
	}
	userHome, err := os.UserHomeDir()
	if err != nil {
		return os.TempDir()
	}
	return filepath.Join(userHome, ".config", "aimee")
}

