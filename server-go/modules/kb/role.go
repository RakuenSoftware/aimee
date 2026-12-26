// Package kb composes the shared-knowledge role from standardized modules. It
// uses the same Vault, PostgreSQL and memory implementations as Server.
package kb

import (
	"context"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/identity"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/supervisor"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const PrincipalRef uint32 = 35
const EventIdentity uint32 = 4096 + PrincipalRef*256 + 1
const StageIdentity uint32 = 1

func NewHandler(home string) (ring.ModuleHandler, error) {
	return identity.NewRoleHandler(home, identity.KB, StageIdentity, "KB role does not match the first-boot identity")
}

// Supervise composes the enabled standardized modules under this immutable role.
func Supervise(ctx context.Context, home, socket, manifest string) error {
	return supervisor.Run(ctx, home, "kb", socket, manifest)
}
