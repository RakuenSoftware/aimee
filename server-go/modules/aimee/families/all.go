// Package families implements the aimee module served families: the store
// operations behind its nineteen event kinds, composed from domain subpackages.
package families

import (
	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/agentwork"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/auth"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/conversation"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/delegation"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/economizer"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/ensemble"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/governance"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/guardrails"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/lifecycle"
	runtimefam "github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/runtime"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/session"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/telemetry"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/workflow"
)

// Re-exported family descriptors and event/stage constants from domain subpackages.
const (
	EventAgentWork    = agentwork.EventAgentWork
	StageAgentWork    = agentwork.StageAgentWork
	EventCheckpoints  = governance.EventCheckpoints
	StageCheckpoints  = governance.StageCheckpoints
	EventConversation = conversation.EventConversation
	StageConversation = conversation.StageConversation
	EventDelegation   = delegation.EventDelegation
	StageDelegation   = delegation.StageDelegation
	EventEnsemble     = ensemble.EventEnsemble
	StageEnsemble     = ensemble.StageEnsemble
	EventGitOwnership   = governance.EventGitOwnership
	StageGitOwnership   = governance.StageGitOwnership
	EventGuardrailState = guardrails.EventGuardrailState
	StageGuardrailState = guardrails.StageGuardrailState
	EventIdentity     = auth.EventIdentity
	StageIdentity     = auth.StageIdentity
	EventJTIReplay    = auth.EventJTIReplay
	StageJTIReplay    = auth.StageJTIReplay
	EventLifecycle    = lifecycle.EventLifecycle
	StageLifecycle    = lifecycle.StageLifecycle
	EventMgmtJWKS     = auth.EventMgmtJWKS
	StageMgmtJWKS     = auth.StageMgmtJWKS
	EventMgmtNonce    = auth.EventMgmtNonce
	StageMgmtNonce    = auth.StageMgmtNonce
	EventPKI          = auth.EventPKI
	StagePKI          = auth.StagePKI
	EventRoundtable   = ensemble.EventRoundtable
	StageRoundtable   = ensemble.StageRoundtable
	EventRuntime      = runtimefam.EventRuntime
	StageRuntime      = runtimefam.StageRuntime
	EventSessions     = session.EventSessions
	StageSessions     = session.StageSessions
	EventTelemetry    = telemetry.EventTelemetry
	StageTelemetry    = telemetry.StageTelemetry
	EventWorkflow     = workflow.EventWorkflow
	StageWorkflow     = workflow.StageWorkflow
	NoteLearningProjectionQueued = telemetry.NoteLearningProjectionQueued
	EventState        = economizer.EventState
	StageState        = economizer.StageState
	StateMax          = economizer.StateMax
	KeyMax            = economizer.KeyMax
)

// Re-exported store.Family bindings from domain subpackages.
var (
	AgentWork    = agentwork.AgentWork
	Checkpoints  = governance.Checkpoints
	Conversation   = conversation.Conversation
	Delegation     = delegation.Delegation
	Ensemble     = ensemble.Ensemble
	GitOwnership   = governance.GitOwnership
	GuardrailState = guardrails.GuardrailState
	Identity     = auth.Identity
	JTIReplay    = auth.JTIReplay
	Lifecycle    = lifecycle.Lifecycle
	MgmtJWKS     = auth.MgmtJWKS
	MgmtNonce    = auth.MgmtNonce
	PKI          = auth.PKI
	Roundtable   = ensemble.Roundtable
	Runtime      = runtimefam.Runtime
	Sessions       = session.Sessions
	Telemetry      = telemetry.Telemetry
	Workflow       = workflow.Workflow
)

// All is every family this module serves.
//
// The store is ONE PostgreSQL module. These are its families -- the event kinds
// it answers on -- not separate stores, and there is no second database behind
// any of them. A different backing store would be a different module, declaring
// its own kinds.
//
// Adding a family here is what makes it reachable; writing one is not enough.
// The mux checks each against the kind formula when it binds them, so a family
// that lands here with the wrong kind fails at startup rather than binding to
// something else's traffic.
//
// Two things this module serves are NOT in here. economizer_state speaks the
// keyed-blob wire rather than fields-v2, so it carries its own handler and
// binds through Mux.Add -- see Binds below. The health probe is a different
// principal entirely and keeps its own pool on purpose, so that it can still
// answer when the shared one is broken.
func All() []store.Family {
	return []store.Family{
		GitOwnership,
		Conversation,
		Ensemble,
		Delegation,
		Sessions,
		Telemetry,
		Workflow,
		GuardrailState,
		AgentWork,
		Runtime,
		Roundtable,
		Identity,
		Checkpoints,
		JTIReplay,
		Lifecycle,
		MgmtJWKS,
		MgmtNonce,
		PKI,
	}
}

// Binds are the stages this module serves with handlers of their own rather
// than through Family dispatch.
func Binds(db store.DB) []store.Bind {
	return []store.Bind{
		economizer.Bind(db),
	}
}
