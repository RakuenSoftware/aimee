package delegation

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/session"
)

type col = famutil.Col
type executionGradeSource = famutil.ExecutionGradeSource

const (
	kStamp           = famutil.KStamp
	kNullStamp       = famutil.KNullStamp
	sessionIRLockSQL = famutil.SessionIRLockSQL

	sessionIRHistorySQL = session.SessionIRHistorySQL
)

var (
	text       = famutil.Text
	num        = famutil.Num
	real_      = famutil.Real
	boolint    = famutil.BoolInt
	selectList = famutil.SelectList
	readOne    = famutil.ReadOne
	readMany   = famutil.ReadMany
	scalar     = famutil.Scalar

	decodeExperienceChild      = famutil.DecodeExperienceChild
	encodeSessionIR            = famutil.EncodeSessionIR
	lockSessionOwners          = famutil.LockSessionOwners
	validDelegateChildIdentity = famutil.ValidDelegateChildIdentity
	validExperienceSource      = famutil.ValidExperienceSource

	newSessionIRHistoryRows = session.NewSessionIRHistoryRows
	sessionIRHistoryProject = session.SessionIRHistoryProject
)
