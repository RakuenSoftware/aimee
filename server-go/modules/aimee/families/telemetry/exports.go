package telemetry

// Exported aliases for cross-family whitebox tests and sibling packages.
const (
	AblationCellCells = ablationCellCells
	ApproachFailureCells = approachFailureCells
	EvalCandidateCells = evalCandidateCells
	OpDelegateExecutionExperienceRecord = opDelegateExecutionExperienceRecord
	OpDelegateExecutionTerminalLookup = opDelegateExecutionTerminalLookup
	OpExecutionTestGradeRecall = opExecutionTestGradeRecall
	OpExecutionTestGradeRecord = opExecutionTestGradeRecord
	OpLearningProjectionAck = opLearningProjectionAck
	OpLearningProjectionClaim = opLearningProjectionClaim
)

type DelegateExperience = delegateExperience
type LocalExecutionTestGrade = localExecutionTestGrade
type ProjectionTicket = projectionTicket

var (
	DelegateExecutionExperienceRecord = delegateExecutionExperienceRecord
	DelegateExecutionTerminalLookup = delegateExecutionTerminalLookup
	ExecutionProofInTerminal = executionProofInTerminal
	ExecutionTestGradeRecall = executionTestGradeRecall
	ExecutionTestGradeRecord = executionTestGradeRecord
	InteractionEventRecord = interactionEventRecord
	LearningProjectionAck = learningProjectionAck
	LearningProjectionClaim = learningProjectionClaim
	MustJSON = mustJSON
	ProcedureEventAppend = procedureEventAppend
	ProcedureEventLoad = procedureEventLoad
)
