package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Which agents in a fleet may serve a delegate packet.
//
// The whole fleet goes at once because the modality relaxation is a decision
// ABOUT the fleet: it fires only when requiring modality would leave nobody and
// dropping it would leave somebody. A per-agent call could not answer it, and a
// caller that answered it itself would hold the interesting half of the rule.

const (
	StageRouteFilter uint32 = 17
	EventRouteFilter uint32 = 6673

	routeFilterRequestMagic  uint32 = 0x51525444 /* "DTRQ" */
	routeFilterResponseMagic uint32 = 0x53525444 /* "DTRS" */
	routeFilterReqHeaderLen         = 24
	routeFilterAgentLen             = 32

	routeFilterMaxAgents = 4096

	routeFilterFlagEnabled    uint32 = 1
	routeFilterFlagHasRole    uint32 = 2
	routeFilterFlagHaveCap    uint32 = 4
	routeFilterFlagDeprecated uint32 = 8
	routeFilterFlagTools      uint32 = 16
)

// handleRouteFilter returns a keep decision per agent, in the order sent.
func handleRouteFilter(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < routeFilterReqHeaderLen || request[4] != wireVersion || request[5] > 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != routeFilterRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	dropDeprecated := request[5] == 1
	r.Skip(4)
	count := r.Count(routeFilterMaxAgents)
	requiredCaps := r.U32()
	minContext := int(r.I32())
	r.Skip(4)
	if r.Bad() || r.Remaining() != count*routeFilterAgentLen {
		return nil, ring.ModuleStatusInvalidRequest
	}

	agents := make([]RouteAgent, count)
	for i := 0; i < count; i++ {
		flags := r.U32()
		agents[i] = RouteAgent{
			Enabled:         flags&routeFilterFlagEnabled != 0,
			HasRole:         flags&routeFilterFlagHasRole != 0,
			HaveCap:         flags&routeFilterFlagHaveCap != 0,
			Deprecated:      flags&routeFilterFlagDeprecated != 0,
			ToolsEnabled:    flags&routeFilterFlagTools != 0,
			CapFlags:        r.U32(),
			OverrideContext: int(r.I32()),
			CatalogContext:  int(r.I32()),
			CLIContext:      int(r.I32()),
		}
		r.Skip(routeFilterAgentLen - 20)
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	result := RouteFilter(agents, requiredCaps, minContext, dropDeprecated)

	w := wire.NewWriter(16 + count*4)
	w.U32(routeFilterResponseMagic)
	w.U32(uint32(result.Kept))
	w.BoolU32(result.Relaxed)
	w.U32(result.EffectiveCaps)
	for _, keep := range result.Keep {
		w.BoolU32(keep)
	}
	return w.Buf, ring.ModuleStatusOK
}
