// Package git implements the git-operation process wire contract.
package git

import (
	"bytes"
	"encoding/json"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventKind        uint32 = 7425
	EventRefValidate uint32 = 7426
	EventCIGrade     uint32 = 7427
	StageOperation   uint32 = 1
	StageRefValidate uint32 = 2
	StageCIGrade     uint32 = 3

	// Stages 4-6 are the destination for the I/O that still lives in C: the
	// forge HTTP client, credential resolution, and the verify pipeline. They
	// are declared with the rest of the wire contract so the port lands one
	// caller at a time against a fixed stage table rather than renumbering as
	// it goes. No handler serves them yet.
	EventForgeRequest uint32 = 7428
	EventCredResolve  uint32 = 7429
	EventVerifyRun    uint32 = 7430
	StageForgeRequest uint32 = 4
	StageCredResolve  uint32 = 5
	StageVerifyRun    uint32 = 6

	requestMagic     uint32 = 0x53504f47
	responseMagic    uint32 = 0x534c4347
	refRequestMagic  uint32 = 0x46455247
	refResponseMagic uint32 = 0x4c415647
	wireVersion      byte   = 1
	opMax                   = 15
	requestLen              = 24
	responseLen             = 12
	refMax                  = 200
	refRequestLen           = 208
	refResponseLen          = 8
)

const (
	OperationUnsupported uint32 = iota
	OperationStatus
	OperationLog
	OperationDiff
	OperationBranch
	OperationFetch
	OperationPull
	OperationPush
	OperationCheckout
	OperationCommit
	OperationPR
)

var operations = map[string]uint32{
	"status": OperationStatus, "log": OperationLog, "diff": OperationDiff,
	"branch": OperationBranch, "fetch": OperationFetch, "pull": OperationPull,
	"push": OperationPush, "checkout": OperationCheckout, "commit": OperationCommit,
	"pr": OperationPR,
}

func validRef(ref string) bool {
	if ref == "" || ref[0] == '-' || strings.Contains(ref, "..") {
		return false
	}
	for index := 0; index < len(ref); index++ {
		char := ref[index]
		if !((char >= 'A' && char <= 'Z') || (char >= 'a' && char <= 'z') ||
			(char >= '0' && char <= '9') || char == '.' || char == '_' || char == '/' || char == '-') {
			return false
		}
	}
	return true
}

// Handle classifies Git operations and validates refs without repository I/O.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	return NewHandler(nil)(invocation, request)
}

// NewHandler binds the process's separately authenticated egress client. A nil
// transport leaves network stages fail closed while pure git stages still work.
func NewHandler(executor egress.Executor) ring.ModuleHandler {
	return func(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
		switch invocation.StageID {
		case StagePRWatch:
			return handlePRWatch(defaultPRWatchManager, invocation, request)
		case StageVerifySelect:
			return handleVerifySelect(invocation, request)
		case StageVerifyConfigParse:
			return handleVerifyConfigParse(invocation, request)
		case StageForgeRequest:
			return handleForgeRequest(executor, invocation, request)
		case StageCredResolve:
			return handleCredResolve(invocation, request)
		case StageVerifyRun:
			return handleVerifyState(invocation, request)
		case StageCIGrade:
			// JSON, not the fixed binary framing the other two stages use: a forge
			// payload is arbitrarily large and its shape is the forge's, not ours.
			var decoded CIGradeRequest
			if err := json.Unmarshal(request, &decoded); err != nil {
				return nil, ring.ModuleStatusInvalidRequest
			}
			if invocation.Cancelled() {
				return nil, ring.ModuleStatusCancelled
			}
			encoded, err := json.Marshal(CIGradeResponse{
				Verdict: GradeCI(decoded.CheckRuns, decoded.CombinedStatus),
			})
			if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
				return nil, ring.ModuleStatusInternal
			}
			return encoded, ring.ModuleStatusOK
		case StageOperation:
			if len(request) != requestLen || request[4] != wireVersion || request[5] != 0 ||
				request[7] != 0 || request[6] == 0 || request[6] > opMax {
				return nil, ring.ModuleStatusInvalidRequest
			}
			r := wire.NewReader(request, 0)
			if r.U32() != requestMagic {
				return nil, ring.ModuleStatusInvalidRequest
			}
			if invocation.Cancelled() {
				return nil, ring.ModuleStatusCancelled
			}
			operation := operations[string(request[8:8+int(request[6])])]
			w := wire.NewWriter(responseLen)
			w.U32(responseMagic)
			w.U32(operation)
			w.BoolU32(operation == OperationFetch || operation == OperationPull || operation == OperationPush)
			return w.Buf, ring.ModuleStatusOK
		case StageRefValidate:
			if len(request) != refRequestLen || request[4] != wireVersion || request[5] != 0 {
				return nil, ring.ModuleStatusInvalidRequest
			}
			r := wire.NewReader(request, 0)
			if r.U32() != refRequestMagic {
				return nil, ring.ModuleStatusInvalidRequest
			}
			r.Skip(2)
			refLen := int(r.U16())
			if refLen == 0 || refLen > refMax {
				return nil, ring.ModuleStatusInvalidRequest
			}
			ref := request[8 : 8+refLen]
			if bytes.IndexByte(ref, 0) >= 0 {
				return nil, ring.ModuleStatusInvalidRequest
			}
			if invocation.Cancelled() {
				return nil, ring.ModuleStatusCancelled
			}
			w := wire.NewWriter(refResponseLen)
			w.U32(refResponseMagic)
			w.BoolU32(validRef(string(ref)))
			return w.Buf, ring.ModuleStatusOK
		default:
			return nil, ring.ModuleStatusInvalidRequest
		}
	}
}
