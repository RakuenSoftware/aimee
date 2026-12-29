// Package server composes the single-user role from standardized modules. Its
// first-boot identity is immutable; connecting to a KB does not change it.
package server

import (
	"context"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/identity"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/supervisor"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const PrincipalRef uint32 = 34
const EventIdentity uint32 = 4096 + PrincipalRef*256 + 1
const StageIdentity uint32 = 1

func NewHandler(home string) (ring.ModuleHandler, error) {
	idHandler, err := identity.NewRoleHandler(home, identity.Server, StageIdentity, "server role does not match the first-boot identity")
	if err != nil {
		return nil, err
	}
	return func(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
		if invocation.StageID == StageOtelExport {
			return handleOtelExport(invocation, frame)
		}
		return idHandler(invocation, frame)
	}, nil
}

// Supervise composes the enabled standardized modules under this immutable role.
func Supervise(ctx context.Context, home, socket, manifest string) error {
	return supervisor.Run(ctx, home, "server", socket, manifest)
}
