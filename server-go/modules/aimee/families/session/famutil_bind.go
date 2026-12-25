package session

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

const (
	sessionIRLockSQL = famutil.SessionIRLockSQL
)

var (
	boundedMax                 = famutil.SessionBoundedMax
	collect                    = famutil.Collect
	encodeSessionIR            = famutil.EncodeSessionIR
	enqueueLearningProjection  = famutil.EnqueueLearningProjection
	likeContains               = famutil.LikeContains
	validDelegateChildIdentity = famutil.ValidDelegateChildIdentity
)
