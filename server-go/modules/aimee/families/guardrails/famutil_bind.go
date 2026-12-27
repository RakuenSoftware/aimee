package guardrails

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/session"
)

var (
	sessionOperatorCancelLock = session.SessionOperatorCancelLock
	sessionActionTurnAdmitted = session.SessionActionTurnAdmitted
	sessionExplorationApply   = session.SessionExplorationApply
)
