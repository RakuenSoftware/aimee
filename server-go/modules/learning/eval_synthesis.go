package learning

import (
	"bytes"
	"encoding/json"
	"fmt"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventEvalSynthesis uint32 = 6148
	StageEvalSynthesis uint32 = 4

	evalMaxField  = 512
	evalForbidden = "<>[]|#\\`${}"
	evalFNVPrime  = uint64(1099511628211)
	evalFNVBasisA = uint64(1469598103934665603)
	evalFNVBasisB = uint64(0x9e3779b97f4a7c15)
)

type EvalFailure struct {
	Origin      string `json:"origin"`
	OriginRef   string `json:"origin_ref"`
	Role        string `json:"role"`
	Prompt      string `json:"prompt"`
	FailureMode string `json:"failure_mode"`
	CheckType   string `json:"check_type"`
	CheckValue  string `json:"check_value"`
}

type EvalSynthesisRequest struct {
	Version  int         `json:"version"`
	Op       string      `json:"op"`
	TaskName string      `json:"task_name,omitempty"`
	Failure  EvalFailure `json:"failure"`
}

type EvalSynthesisResponse struct {
	Admissible bool   `json:"admissible"`
	Valid      bool   `json:"valid"`
	Signature  string `json:"signature,omitempty"`
	TaskName   string `json:"task_name,omitempty"`
	TaskJSON   string `json:"task_json,omitempty"`
}

func evalTextAdmissible(s string) bool {
	if len(s) > evalMaxField {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c < 0x20 || c >= 0x7f {
			return false
		}
		if strings.IndexByte(evalForbidden, c) >= 0 {
			return false
		}
	}
	return true
}

func evalFailureAdmissible(f EvalFailure) bool {
	return evalTextAdmissible(f.Origin) &&
		evalTextAdmissible(f.OriginRef) &&
		evalTextAdmissible(f.Role) &&
		evalTextAdmissible(f.Prompt) &&
		evalTextAdmissible(f.FailureMode) &&
		evalTextAdmissible(f.CheckType) &&
		evalTextAdmissible(f.CheckValue)
}

func normalizeEvalField(src string) string {
	var out [evalMaxField]byte
	o := 0
	pendingSpace := false
	for i := 0; i < len(src) && o < evalMaxField; i++ {
		c := src[i]
		isAlnum := (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
		if isAlnum {
			if pendingSpace && o > 0 && o < evalMaxField {
				out[o] = ' '
				o++
			}
			pendingSpace = false
			if o < evalMaxField {
				if c >= 'A' && c <= 'Z' {
					c += 'a' - 'A'
				}
				out[o] = c
				o++
			}
		} else if o > 0 {
			pendingSpace = true
		}
	}
	return string(out[:o])
}

func evalFNV1aSeeded(basis uint64, fields [4]string) uint64 {
	h := basis
	for _, field := range fields {
		norm := normalizeEvalField(field)
		for i := 0; i < len(norm); i++ {
			h = (h ^ uint64(norm[i])) * evalFNVPrime
		}
		h = (h ^ 0x1f) * evalFNVPrime
	}
	return h
}

// SynthesizeEvalSignature validates admissibility and computes the 32-hex
// signature and deterministic regression task name.
func SynthesizeEvalSignature(f EvalFailure) EvalSynthesisResponse {
	if !evalFailureAdmissible(f) {
		return EvalSynthesisResponse{Admissible: false, Valid: false}
	}
	role := f.Role
	if role == "" {
		role = "execute"
	}
	fields := [4]string{role, f.FailureMode, f.CheckType, f.CheckValue}
	a := evalFNV1aSeeded(evalFNVBasisA, fields)
	b := evalFNV1aSeeded(evalFNVBasisB, fields)
	sig := fmt.Sprintf("%016x%016x", a, b)
	return EvalSynthesisResponse{
		Admissible: true,
		Valid:      true,
		Signature:  sig,
		TaskName:   "regression-" + sig[:12],
	}
}

type evalSuccessCheck struct {
	Type  string `json:"type"`
	Value string `json:"value"`
}

type evalTaskProvenance struct {
	Synthesized bool   `json:"synthesized"`
	Origin      string `json:"origin"`
	OriginRef   string `json:"origin_ref"`
	FailureMode string `json:"failure_mode"`
}

type evalRenderedTask struct {
	Name         string             `json:"name"`
	Prompt       string             `json:"prompt"`
	Role         string             `json:"role"`
	SuccessCheck *evalSuccessCheck  `json:"success_check,omitempty"`
	MaxTurns     int                `json:"max_turns"`
	Provenance   evalTaskProvenance `json:"provenance"`
}

// BuildEvalTaskJSON validates admissibility and renders the regression task JSON
// with parity against learning_eval_build_task in learning_eval_synthesis.c.
func BuildEvalTaskJSON(f EvalFailure, taskName string) EvalSynthesisResponse {
	if !evalFailureAdmissible(f) {
		return EvalSynthesisResponse{Admissible: false, Valid: false}
	}
	if taskName == "" || f.Prompt == "" {
		return EvalSynthesisResponse{Admissible: true, Valid: false}
	}
	hasCheck := f.CheckType != ""
	if hasCheck && f.CheckType == "contains" && f.CheckValue == "" {
		return EvalSynthesisResponse{Admissible: true, Valid: false}
	}
	role := f.Role
	if role == "" {
		role = "execute"
	}
	task := evalRenderedTask{
		Name:     taskName,
		Prompt:   f.Prompt,
		Role:     role,
		MaxTurns: 10,
		Provenance: evalTaskProvenance{
			Synthesized: true,
			Origin:      f.Origin,
			OriginRef:   f.OriginRef,
			FailureMode: f.FailureMode,
		},
	}
	if hasCheck {
		task.SuccessCheck = &evalSuccessCheck{Type: f.CheckType, Value: f.CheckValue}
	}
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(task); err != nil {
		return EvalSynthesisResponse{Admissible: true, Valid: false}
	}
	return EvalSynthesisResponse{
		Admissible: true,
		Valid:      true,
		TaskJSON:   strings.TrimSuffix(buf.String(), "\n"),
	}
}

func handleEvalSynthesis(request []byte) ([]byte, ring.ModuleStatus) {
	var req EvalSynthesisRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp EvalSynthesisResponse
	switch req.Op {
	case "signature":
		resp = SynthesizeEvalSignature(req.Failure)
	case "build_task":
		resp = BuildEvalTaskJSON(req.Failure, req.TaskName)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
