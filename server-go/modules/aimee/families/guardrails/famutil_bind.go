package guardrails

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/session"
)

var (
	scalar = famutil.Scalar

	sessionOperatorCancelLock = session.SessionOperatorCancelLock
	sessionActionTurnAdmitted = session.SessionActionTurnAdmitted
	sessionExplorationApply   = session.SessionExplorationApply
)
