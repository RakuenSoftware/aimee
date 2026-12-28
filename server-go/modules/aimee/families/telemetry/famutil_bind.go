package telemetry

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

const (
	sessionIRLockSQL             = famutil.SessionIRLockSQL
	NoteLearningProjectionQueued = famutil.NoteLearningProjectionQueued
)

type executionGradeSource = famutil.ExecutionGradeSource

var (
	boundedMax                 = famutil.SessionBoundedMax
	collect                    = famutil.Collect
	decodeExperienceChild      = famutil.DecodeExperienceChild
	encodeSessionIR            = famutil.EncodeSessionIR
	likeContains               = famutil.LikeContains
	lockSessionOwners          = famutil.LockSessionOwners
	projectionEligible         = famutil.ProjectionEligible
	validDelegateChildIdentity = famutil.ValidDelegateChildIdentity
	validExperienceSource      = famutil.ValidExperienceSource
)
