package delegation

// Exported aliases for cross-family whitebox tests and sibling packages.
const (
	AgentJobBindingSQL = agentJobBindingSQL
	LearningCap = learningCap
	OpAgentJobCancelStale = opAgentJobCancelStale
	OpAgentJobCancelUnassigned = opAgentJobCancelUnassigned
	OpAgentJobCanonicalObservation = opAgentJobCanonicalObservation
	OpAgentJobComplete = opAgentJobComplete
	OpAgentJobGet = opAgentJobGet
	OpAgentJobHeartbeatIsStale = opAgentJobHeartbeatIsStale
	OpAgentJobListRecent = opAgentJobListRecent
	OpAgentJobTakeLease = opAgentJobTakeLease
	OpAgentJobUpdate = opAgentJobUpdate
	OpAgentLogEntryList = opAgentLogEntryList
	OpDelegateLearningInjectPrompt = opDelegateLearningInjectPrompt
	OpDelegateLearningRecord = opDelegateLearningRecord
	OpDelegateReservationAdopt = opDelegateReservationAdopt
	OpDelegateReservationGet = opDelegateReservationGet
	OpDelegateReservationSave = opDelegateReservationSave
	OpDelegationCheckpointSave = opDelegationCheckpointSave
	OpDelegationMessageRecord = opDelegationMessageRecord
	OpDelegationSpawnCancelByID = opDelegationSpawnCancelByID
	OpDelegationSpawnCancelRecursive = opDelegationSpawnCancelRecursive
	OpDelegationSpawnCancelStale = opDelegationSpawnCancelStale
	OpDelegationSpawnComplete = opDelegationSpawnComplete
	OpDelegationSpawnCountDescendants = opDelegationSpawnCountDescendants
	OpDelegationSpawnFindRoot = opDelegationSpawnFindRoot
	OpDelegationSpawnIsActive = opDelegationSpawnIsActive
	OpDelegationSpawnIsCancelled = opDelegationSpawnIsCancelled
	OpDelegationSpawnIsStopped = opDelegationSpawnIsStopped
	OpDelegationSpawnListActive = opDelegationSpawnListActive
	OpDelegationSpawnPreempt = opDelegationSpawnPreempt
	OpDelegationSpawnRecord = opDelegationSpawnRecord
	OpDelegationSpawnStatus = opDelegationSpawnStatus
	OpDelegationSpawnStopReason = opDelegationSpawnStopReason
	SpawnCancelRecursiveSQL = spawnCancelRecursiveSQL
	SpawnCountDescendantsSQL = spawnCountDescendantsSQL
	SpawnFindRootSQL = spawnFindRootSQL
	TreeDepthMax = treeDepthMax
)

type AgentJobObservation = agentJobObservation

var (
	AgentJobCanonicalObservation = agentJobCanonicalObservation
	AgentJobCols = agentJobCols
	AgentJobComplete = agentJobComplete
	AgentLogCols = agentLogCols
	DelegateLearningInjectPrompt = delegateLearningInjectPrompt
	DelegateLearningRecord = delegateLearningRecord
)
