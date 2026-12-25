package guardrails

// Exported aliases for cross-family whitebox tests and sibling packages.
const (
	DefaultGuardrailMode = defaultGuardrailMode
	DefaultSessionMode = defaultSessionMode
	DefaultTDDMode = defaultTDDMode
	LoadFields = loadFields
	MaxSeenPaths = maxSeenPaths
	OffAPHitCnt = offAPHitCnt
	OffAPHits = offAPHits
	OffActiveTaskID = offActiveTaskID
	OffDirty = offDirty
	OffFileHashCnt = offFileHashCnt
	OffFileHashes = offFileHashes
	OffGuardrailMode = offGuardrailMode
	OffHookCalls = offHookCalls
	OffIsDelegate = offIsDelegate
	OffOrchEdits = offOrchEdits
	OffOrchNudge = offOrchNudge
	OffReadPathCnt = offReadPathCnt
	OffReadPaths = offReadPaths
	OffSeenCount = offSeenCount
	OffSeenPaths = offSeenPaths
	OffSessionMode = offSessionMode
	OffSid = offSid
	OffSkillSymbols = offSkillSymbols
	OffSkillTDD = offSkillTDD
	OffSkillWaiting = offSkillWaiting
	OffTDDMode = offTDDMode
	OffTDDWriteCnt = offTDDWriteCnt
	OffTDDWrites = offTDDWrites
	OffWorktreeCnt = offWorktreeCnt
	OffWorktrees = offWorktrees
	OpSessionStateDelete = opSessionStateDelete
	OpSessionStateExists = opSessionStateExists
	OpSessionStateList = opSessionStateList
	OpSessionStateListExpired = opSessionStateListExpired
	OpSessionStateLoad = opSessionStateLoad
	OpSessionStateSave = opSessionStateSave
	SaveFields = saveFields
)

type GovernedActionRequest = governedActionRequest
type TaskPreparedView = taskPreparedView
type TaskProjectionBinding = taskProjectionBinding
type TaskProjectionItem = taskProjectionItem
type TaskProjectionRequest = taskProjectionRequest
type TaskProjectionState = taskProjectionState

func (state *taskProjectionState) ReleasePending() { state.releasePending() }

var (
	CountIn = countIn
	GovernedActionApply = governedActionApply
	HashFromStored = hashFromStored
	HashToStored = hashToStored
	SessionStateLoad = sessionStateLoad
	SessionStateSave = sessionStateSave
	TaskDigest = taskDigest
	TaskProjectionPromotion = taskProjectionPromotion
	TaskPromotionReceipt = taskPromotionReceipt
)
