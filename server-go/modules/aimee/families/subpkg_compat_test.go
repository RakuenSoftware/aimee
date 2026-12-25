package families

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/delegation"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/guardrails"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/session"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/telemetry"
)

type colKind = famutil.ColKind
type col = famutil.Col
type executionGradeSource = famutil.ExecutionGradeSource

const (
	kText            = famutil.KText
	kInt             = famutil.KInt
	kFloat           = famutil.KFloat
	kStamp           = famutil.KStamp
	kNullStamp       = famutil.KNullStamp
	kBoolInt         = famutil.KBoolInt
	sessionIRLockSQL = famutil.SessionIRLockSQL
)

var (
	text                    = famutil.Text
	num                     = famutil.Num
	real_                   = famutil.Real
	boolint                 = famutil.BoolInt
	selectList              = famutil.SelectList
	readOne                 = famutil.ReadOne
	readMany                = famutil.ReadMany
	scalar                  = famutil.Scalar
	likeContains            = famutil.LikeContains
	likePrefix              = famutil.LikePrefix
	collectStrings          = famutil.CollectStrings
	encodeSessionIR         = famutil.EncodeSessionIR
	newSessionIRHistoryRows = session.NewSessionIRHistoryRows
)

const (
	agentJobBindingSQL = delegation.AgentJobBindingSQL
	learningCap = delegation.LearningCap
	opAgentJobCancelStale = delegation.OpAgentJobCancelStale
	opAgentJobCancelUnassigned = delegation.OpAgentJobCancelUnassigned
	opAgentJobCanonicalObservation = delegation.OpAgentJobCanonicalObservation
	opAgentJobComplete = delegation.OpAgentJobComplete
	opAgentJobGet = delegation.OpAgentJobGet
	opAgentJobHeartbeatIsStale = delegation.OpAgentJobHeartbeatIsStale
	opAgentJobListRecent = delegation.OpAgentJobListRecent
	opAgentJobTakeLease = delegation.OpAgentJobTakeLease
	opAgentJobUpdate = delegation.OpAgentJobUpdate
	opAgentLogEntryList = delegation.OpAgentLogEntryList
	opDelegateLearningInjectPrompt = delegation.OpDelegateLearningInjectPrompt
	opDelegateLearningRecord = delegation.OpDelegateLearningRecord
	opDelegateReservationAdopt = delegation.OpDelegateReservationAdopt
	opDelegateReservationGet = delegation.OpDelegateReservationGet
	opDelegateReservationSave = delegation.OpDelegateReservationSave
	opDelegationCheckpointSave = delegation.OpDelegationCheckpointSave
	opDelegationMessageRecord = delegation.OpDelegationMessageRecord
	opDelegationSpawnCancelByID = delegation.OpDelegationSpawnCancelByID
	opDelegationSpawnCancelRecursive = delegation.OpDelegationSpawnCancelRecursive
	opDelegationSpawnCancelStale = delegation.OpDelegationSpawnCancelStale
	opDelegationSpawnComplete = delegation.OpDelegationSpawnComplete
	opDelegationSpawnCountDescendants = delegation.OpDelegationSpawnCountDescendants
	opDelegationSpawnFindRoot = delegation.OpDelegationSpawnFindRoot
	opDelegationSpawnIsActive = delegation.OpDelegationSpawnIsActive
	opDelegationSpawnIsCancelled = delegation.OpDelegationSpawnIsCancelled
	opDelegationSpawnIsStopped = delegation.OpDelegationSpawnIsStopped
	opDelegationSpawnListActive = delegation.OpDelegationSpawnListActive
	opDelegationSpawnPreempt = delegation.OpDelegationSpawnPreempt
	opDelegationSpawnRecord = delegation.OpDelegationSpawnRecord
	opDelegationSpawnStatus = delegation.OpDelegationSpawnStatus
	opDelegationSpawnStopReason = delegation.OpDelegationSpawnStopReason
	spawnCancelRecursiveSQL = delegation.SpawnCancelRecursiveSQL
	spawnCountDescendantsSQL = delegation.SpawnCountDescendantsSQL
	spawnFindRootSQL = delegation.SpawnFindRootSQL
	treeDepthMax = delegation.TreeDepthMax
)
type agentJobObservation = delegation.AgentJobObservation
var (
	agentJobCanonicalObservation = delegation.AgentJobCanonicalObservation
	agentJobCols = delegation.AgentJobCols
	agentJobComplete = delegation.AgentJobComplete
	agentLogCols = delegation.AgentLogCols
	delegateLearningInjectPrompt = delegation.DelegateLearningInjectPrompt
	delegateLearningRecord = delegation.DelegateLearningRecord
)

const (
	defaultGuardrailMode = guardrails.DefaultGuardrailMode
	defaultSessionMode = guardrails.DefaultSessionMode
	defaultTDDMode = guardrails.DefaultTDDMode
	loadFields = guardrails.LoadFields
	maxSeenPaths = guardrails.MaxSeenPaths
	offAPHitCnt = guardrails.OffAPHitCnt
	offAPHits = guardrails.OffAPHits
	offActiveTaskID = guardrails.OffActiveTaskID
	offDirty = guardrails.OffDirty
	offFileHashCnt = guardrails.OffFileHashCnt
	offFileHashes = guardrails.OffFileHashes
	offGuardrailMode = guardrails.OffGuardrailMode
	offHookCalls = guardrails.OffHookCalls
	offIsDelegate = guardrails.OffIsDelegate
	offOrchEdits = guardrails.OffOrchEdits
	offOrchNudge = guardrails.OffOrchNudge
	offReadPathCnt = guardrails.OffReadPathCnt
	offReadPaths = guardrails.OffReadPaths
	offSeenCount = guardrails.OffSeenCount
	offSeenPaths = guardrails.OffSeenPaths
	offSessionMode = guardrails.OffSessionMode
	offSid = guardrails.OffSid
	offSkillSymbols = guardrails.OffSkillSymbols
	offSkillTDD = guardrails.OffSkillTDD
	offSkillWaiting = guardrails.OffSkillWaiting
	offTDDMode = guardrails.OffTDDMode
	offTDDWriteCnt = guardrails.OffTDDWriteCnt
	offTDDWrites = guardrails.OffTDDWrites
	offWorktreeCnt = guardrails.OffWorktreeCnt
	offWorktrees = guardrails.OffWorktrees
	opSessionStateDelete = guardrails.OpSessionStateDelete
	opSessionStateExists = guardrails.OpSessionStateExists
	opSessionStateList = guardrails.OpSessionStateList
	opSessionStateListExpired = guardrails.OpSessionStateListExpired
	opSessionStateLoad = guardrails.OpSessionStateLoad
	opSessionStateSave = guardrails.OpSessionStateSave
	saveFields = guardrails.SaveFields
)
type governedActionRequest = guardrails.GovernedActionRequest
type taskPreparedView = guardrails.TaskPreparedView
type taskProjectionBinding = guardrails.TaskProjectionBinding
type taskProjectionItem = guardrails.TaskProjectionItem
type taskProjectionRequest = guardrails.TaskProjectionRequest
type taskProjectionState = guardrails.TaskProjectionState
var (
	countIn = guardrails.CountIn
	governedActionApply = guardrails.GovernedActionApply
	hashFromStored = guardrails.HashFromStored
	hashToStored = guardrails.HashToStored
	sessionStateLoad = guardrails.SessionStateLoad
	sessionStateSave = guardrails.SessionStateSave
	taskDigest = guardrails.TaskDigest
	taskProjectionPromotion = guardrails.TaskProjectionPromotion
	taskPromotionReceipt = guardrails.TaskPromotionReceipt
)

const (
	externalSDKHistoryScope = session.ExternalSDKHistoryScope
	legacyPrimaryTextMaxBytes = session.LegacyPrimaryTextMaxBytes
	nativeRecoveryFenceSQL = session.NativeRecoveryFenceSQL
	opPersonaDeliveryClaim = session.OpPersonaDeliveryClaim
	opPersonaDeliveryFinish = session.OpPersonaDeliveryFinish
	opPrimarySessionGetLatest = session.OpPrimarySessionGetLatest
	opServerSessionCount = session.OpServerSessionCount
	opServerSessionCreate = session.OpServerSessionCreate
	opServerSessionDelete = session.OpServerSessionDelete
	opServerSessionDeleteExpired = session.OpServerSessionDeleteExpired
	opServerSessionGet = session.OpServerSessionGet
	opServerSessionListExpired = session.OpServerSessionListExpired
	opServerSessionListRecent = session.OpServerSessionListRecent
	opServerSessionPrimaryGet = session.OpServerSessionPrimaryGet
	opServerSessionPrimarySet = session.OpServerSessionPrimarySet
	opServerSessionSearchByTitle = session.OpServerSessionSearchByTitle
	opSessionHarnessBind = session.OpSessionHarnessBind
	opSessionHarnessCompareSwap = session.OpSessionHarnessCompareSwap
	opSessionHarnessGet = session.OpSessionHarnessGet
	opSessionIRAppend = session.OpSessionIRAppend
	opSessionIRAppendVerified = session.OpSessionIRAppendVerified
	opSessionIRCancel = session.OpSessionIRCancel
	opSessionIRHistoryLoad = session.OpSessionIRHistoryLoad
	opSessionIRHistorySave = session.OpSessionIRHistorySave
	opSessionIRPage = session.OpSessionIRPage
	opSessionIRRunningHistoryLoad = session.OpSessionIRRunningHistoryLoad
	opSessionIRSearch = session.OpSessionIRSearch
	opSessionNativeActiveOwned = session.OpSessionNativeActiveOwned
	opSessionNativeEpoch = session.OpSessionNativeEpoch
	opSessionNativeHistory = session.OpSessionNativeHistory
	opSessionNativeOwnerClaim = session.OpSessionNativeOwnerClaim
	opSessionNativeReconcile = session.OpSessionNativeReconcile
	opSessionNativeReservationFinish = session.OpSessionNativeReservationFinish
	opSessionNativeReservationLookup = session.OpSessionNativeReservationLookup
	opSessionNativeReservationReconcile = session.OpSessionNativeReservationReconcile
	opSessionNativeReserve = session.OpSessionNativeReserve
	opSessionNativeSourceAppend = session.OpSessionNativeSourceAppend
	opSessionStaleReads = session.OpSessionStaleReads
	opSessionToolSourceAppend = session.OpSessionToolSourceAppend
	opSessionToolSourceHistorySave = session.OpSessionToolSourceHistorySave
	opSessionWritePathRecord = session.OpSessionWritePathRecord
	opWebchatLiveGet = session.OpWebchatLiveGet
	opWebchatLiveSet = session.OpWebchatLiveSet
	operatorCancelPayload = session.OperatorCancelPayload
	originalInputInterleavedSQL = session.OriginalInputInterleavedSQL
	originalInputMessageSQL = session.OriginalInputMessageSQL
	originalInputPresenceSQL = session.OriginalInputPresenceSQL
	originalInputTurnOccupiedSQL = session.OriginalInputTurnOccupiedSQL
	personaDelivered = session.PersonaDelivered
	personaInFlight = session.PersonaInFlight
	personaUnclaimed = session.PersonaUnclaimed
	primaryGetLatestSQL = session.PrimaryGetLatestSQL
	sessionHarnessBindSQL = session.SessionHarnessBindSQL
	sessionIRExistingSQL = session.SessionIRExistingSQL
	sessionIRHistoryExistingBatchSQL = session.SessionIRHistoryExistingBatchSQL
	sessionIRHistoryInsertBatchSQL = session.SessionIRHistoryInsertBatchSQL
	sessionIRHistoryLockSQL = session.SessionIRHistoryLockSQL
	sessionIRHistoryPageSize = session.SessionIRHistoryPageSize
	sessionIRHistorySQL = session.SessionIRHistorySQL
	sessionIRInsertSQL = session.SessionIRInsertSQL
	sessionIRRunningHistorySQL = session.SessionIRRunningHistorySQL
	sessionSearchExternalCommitSQL = session.SessionSearchExternalCommitSQL
	sessionSearchResponseMax = session.SessionSearchResponseMax
)
type historyAppendEntry = session.HistoryAppendEntry
type inputDeliveryIntent = session.InputDeliveryIntent
type inputDeliveryRecord = session.InputDeliveryRecord
type inputPlanRecord = session.InputPlanRecord
type interruptionObservation = session.InterruptionObservation
type nativeHistorySource = session.NativeHistorySource
type nativeOwnedMessage = session.NativeOwnedMessage
type nativeOwnerRequest = session.NativeOwnerRequest
type nativeReservation = session.NativeReservation
type nativeReservationRequest = session.NativeReservationRequest
type sessionIRHistoryRows = session.SessionIRHistoryRows
var (
	chatlogSessionDelete = session.ChatlogSessionDelete
	chatlogSessionPickIdle = session.ChatlogSessionPickIdle
	chatlogTurnAppend = session.ChatlogTurnAppend
	deliveryHash = session.DeliveryHash
	errSessionIRUnfinishedExecution = session.ErrSessionIRUnfinishedExecution
	legacyPrimaryText = session.LegacyPrimaryText
	nativeHex = session.NativeHex
	nativeOwnerLifecycle = session.NativeOwnerLifecycle
	nativeRecoveryFenced = session.NativeRecoveryFenced
	nativeSnapshotExtends = session.NativeSnapshotExtends
	nativeUnansweredCalls = session.NativeUnansweredCalls
	orderSessionIRObservationTurns = session.OrderSessionIRObservationTurns
	originalInputDeliveryConflict = session.OriginalInputDeliveryConflict
	searchClip = session.SearchClip
	searchText = session.SearchText
	serverSessionCreate = session.ServerSessionCreate
	sessionActionTurnAdmitted = session.SessionActionTurnAdmitted
	sessionExplorationApply = session.SessionExplorationApply
	sessionHarnessBind = session.SessionHarnessBind
	sessionHarnessCompareSwap = session.SessionHarnessCompareSwap
	sessionHarnessGet = session.SessionHarnessGet
	sessionIRAppend = session.SessionIRAppend
	sessionIRAppendInternal = session.SessionIRAppendInternal
	sessionIRAppendVerified = session.SessionIRAppendVerified
	sessionIRCancel = session.SessionIRCancel
	sessionIRHistoryImport = session.SessionIRHistoryImport
	sessionIRHistoryLoad = session.SessionIRHistoryLoad
	sessionIRHistoryProject = session.SessionIRHistoryProject
	sessionIRHistorySave = session.SessionIRHistorySave
	sessionIRHistorySaveInputAuthorized = session.SessionIRHistorySaveInputAuthorized
	sessionIRPage = session.SessionIRPage
	sessionIRProofBindings = session.SessionIRProofBindings
	sessionIRRunningHistoryLoad = session.SessionIRRunningHistoryLoad
	sessionIRSearch = session.SessionIRSearch
	sessionInputAttachmentAppend = session.SessionInputAttachmentAppend
	sessionInputDeliveryAck = session.SessionInputDeliveryAck
	sessionInputDeliveryBegin = session.SessionInputDeliveryBegin
	sessionInputPlanReserve = session.SessionInputPlanReserve
	sessionInputPlanTerminal = session.SessionInputPlanTerminal
	sessionInputPlannedBegin = session.SessionInputPlannedBegin
	sessionNativeActiveOwned = session.SessionNativeActiveOwned
	sessionNativeEpoch = session.SessionNativeEpoch
	sessionNativeHistory = session.SessionNativeHistory
	sessionNativeOwnerClaim = session.SessionNativeOwnerClaim
	sessionNativeReconcile = session.SessionNativeReconcile
	sessionNativeReservationFinish = session.SessionNativeReservationFinish
	sessionNativeReservationLookup = session.SessionNativeReservationLookup
	sessionNativeReservationReconcile = session.SessionNativeReservationReconcile
	sessionNativeReserve = session.SessionNativeReserve
	sessionOperatorCancelLock = session.SessionOperatorCancelLock
	sessionPrimaryGet = session.SessionPrimaryGet
	sessionPrimarySet = session.SessionPrimarySet
	sourceHistoryVisibleDigest = session.SourceHistoryVisibleDigest
	toolSourceHistoryPreserved = session.ToolSourceHistoryPreserved
	validSessionIREvent = session.ValidSessionIREvent
)

const (
	ablationCellCells = telemetry.AblationCellCells
	approachFailureCells = telemetry.ApproachFailureCells
	evalCandidateCells = telemetry.EvalCandidateCells
	opDelegateExecutionExperienceRecord = telemetry.OpDelegateExecutionExperienceRecord
	opDelegateExecutionTerminalLookup = telemetry.OpDelegateExecutionTerminalLookup
	opExecutionTestGradeRecall = telemetry.OpExecutionTestGradeRecall
	opExecutionTestGradeRecord = telemetry.OpExecutionTestGradeRecord
	opLearningProjectionAck = telemetry.OpLearningProjectionAck
	opLearningProjectionClaim = telemetry.OpLearningProjectionClaim
)
type delegateExperience = telemetry.DelegateExperience
type localExecutionTestGrade = telemetry.LocalExecutionTestGrade
type projectionTicket = telemetry.ProjectionTicket
var (
	delegateExecutionExperienceRecord = telemetry.DelegateExecutionExperienceRecord
	delegateExecutionTerminalLookup = telemetry.DelegateExecutionTerminalLookup
	executionProofInTerminal = telemetry.ExecutionProofInTerminal
	executionTestGradeRecall = telemetry.ExecutionTestGradeRecall
	executionTestGradeRecord = telemetry.ExecutionTestGradeRecord
	interactionEventRecord = telemetry.InteractionEventRecord
	learningProjectionAck = telemetry.LearningProjectionAck
	learningProjectionClaim = telemetry.LearningProjectionClaim
	mustJSON = telemetry.MustJSON
	procedureEventAppend = telemetry.ProcedureEventAppend
	procedureEventLoad = telemetry.ProcedureEventLoad
)
