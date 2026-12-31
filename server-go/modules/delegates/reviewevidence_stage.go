package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Did a review look at what it reviewed?
//
// The caller supplies the two facts this side cannot compute -- whether the
// review target came in the prompt, and whether the worktree is dirty -- and
// gets back what to check and what is already wrong.

const (
	StageReviewEvidence uint32 = 20
	EventReviewEvidence uint32 = 6676

	reviewEvidenceRequestMagic  uint32 = 0x51455244 /* "DREQ" */
	reviewEvidenceResponseMagic uint32 = 0x53455244 /* "DRES" */
	reviewEvidenceHeaderLen            = 16

	reviewFlagTargetProvided uint32 = 1 << 0
	reviewFlagWorktreeDirty  uint32 = 1 << 1
	reviewFlagPolicyOnly     uint32 = 1 << 2

	reviewFlagsKnown = reviewFlagTargetProvided | reviewFlagWorktreeDirty | reviewFlagPolicyOnly

	reviewVerdictGuarded       uint32 = 1 << 0
	reviewVerdictCheckSnippets uint32 = 1 << 1
	reviewVerdictContradiction uint32 = 1 << 2

	reviewRoleMax = 64
)

func handleReviewEvidence(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < reviewEvidenceHeaderLen ||
		request[4] != wireVersion || request[5] != 0 || request[6] != 0 || request[7] != 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := wire.NewReader(request, 0)
	if r.U32() != reviewEvidenceRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r.Skip(4)
	flags := r.U32()
	if flags&^reviewFlagsKnown != 0 {
		// An unknown flag means the caller believes it is sending a fact this
		// module reads. Judging the evidence while ignoring part of it is worse
		// than not judging it.
		return nil, ring.ModuleStatusInvalidRequest
	}

	roleLen := r.Count(reviewRoleMax)
	role := r.FixedStr(roleLen)
	if r.Bad() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	response := r.FixedStr(r.Remaining())

	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	var v ReviewEvidenceVerdict
	if flags&reviewFlagPolicyOnly != 0 {
		if flags != reviewFlagPolicyOnly || response != "" {
			return nil, ring.ModuleStatusInvalidRequest
		}
		v = reviewEvidenceRolePolicy(role)
	} else {
		v = JudgeReviewEvidence(ReviewEvidenceFacts{
			Role: role, Response: response,
			TargetProvided: flags&reviewFlagTargetProvided != 0,
			WorktreeDirty:  flags&reviewFlagWorktreeDirty != 0,
		})
	}

	var verdict uint32
	if v.Guarded {
		verdict |= reviewVerdictGuarded
	}
	if v.CheckSnippets {
		verdict |= reviewVerdictCheckSnippets
	}
	if v.Contradiction {
		verdict |= reviewVerdictContradiction
	}

	w := wire.NewWriter(8 + len(v.Error))
	w.U32(reviewEvidenceResponseMagic)
	w.U32(verdict)
	w.Buf = append(w.Buf, v.Error...)
	return w.Buf, ring.ModuleStatusOK
}
