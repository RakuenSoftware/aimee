package session

import (
	"context"
	"encoding/json"
	"fmt"
	"strconv"
	"strings"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// The existing session row is the append lock. Appends and retry checks run in
// one transaction, so concurrent producers cannot allocate the same sequence.
// Sequence strings remain exact when consumed by a JavaScript browser.
const sessionIRExistingSQL = `SELECT sequence, turn_id, actor, payload FROM session_ir_events
 WHERE session_id = $1 AND event_id = $2`
const sessionIRInsertSQL = `INSERT INTO session_ir_events
 (session_id, sequence, event_id, turn_id, actor, payload)
 VALUES ($1, (SELECT coalesce(max(sequence), 0) + 1 FROM session_ir_events WHERE session_id = $1),
 $2, $3, $4, $5) RETURNING sequence`

// Bound the store reply before the presentation reducer applies its smaller
// page budget. Continuation always uses the last emitted immutable sequence.
const sessionIRPageSQL = `WITH candidates AS MATERIALIZED (
 SELECT sequence,event_id,turn_id,actor,payload FROM session_ir_events
 WHERE session_id=$1 AND sequence>$2
 AND EXISTS(SELECT 1 FROM server_sessions WHERE id=$1 AND principal=$4)
 ORDER BY session_ir_events.sequence LIMIT $3
), budgeted AS (
 SELECT *,sum(octet_length(turn_id)+octet_length(actor)+octet_length(event_id)+octet_length(payload)+64)
 OVER (ORDER BY candidates.sequence) AS wire_bytes FROM candidates
) SELECT sequence,event_id,turn_id,actor,payload FROM budgeted
 WHERE wire_bytes<=8388608 ORDER BY budgeted.sequence`

// The ordinary append cannot carry verification authority. Only the private
// host operation may persist a proof, and every proof binds the same immutable
// session/turn/actor as its terminal envelope. Schema validity alone never
// establishes actual execution custody or a grade.
func sessionIRAppend(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	return sessionIRAppendInternal(ctx, q, f, false)
}
func sessionIRAppendVerified(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	return sessionIRAppendInternal(ctx, q, f, true)
}
func sessionIRProofBindings(encoded []byte, session, turn, actor string, allowProof bool) bool {
	var event struct {
		Kind    string          `json:"kind"`
		Payload json.RawMessage `json:"payload"`
	}
	if json.Unmarshal(encoded, &event) != nil {
		return false
	}
	if event.Kind == "child_execution" {
		var child canonical.ChildExecutionPayload
		if !canonical.Decode(event.Payload, &child) {
			return false
		}
		if child.LearningBinding == nil {
			return !allowProof
		}
		return allowProof && child.Turn == turn && child.Session != session && canonical.ValidDelegateLearningBinding(child.LearningBinding) && validDelegateChildIdentity(session, child)
	}
	if event.Kind != "execution" {
		return !allowProof
	}
	var payload canonical.ExecutionPayload
	if !canonical.Decode(event.Payload, &payload) {
		return false
	}
	if len(payload.VerificationProofs) == 0 {
		return !allowProof
	}
	if !allowProof || payload.Status != "completed" || len(payload.VerificationProofs) > 8 {
		return false
	}
	// The canonical event validator has admitted every exact proof schema.
	for _, proof := range payload.VerificationProofs {
		if proof.Session != session || proof.Turn != turn || proof.Actor != actor {
			return false
		}
	}
	return true
}

type sessionIRAppendPolicy struct {
	allowProof        bool
	allowInterruption bool
	allowNativeOwner  bool
	allowImport       bool
	allowToolSource   bool
	allowInput        bool
}

func sessionIRAppendInternal(ctx context.Context, q store.Queryer, f []string, allowProof bool) (uint32, []string, error) {
	return sessionIRAppendWithPolicy(ctx, q, f, sessionIRAppendPolicy{allowProof: allowProof})
}

// Shared admission checks are identical for individual and checkpoint appends.
func sessionIRAppendInputValid(f []string, policy sessionIRAppendPolicy) (string, bool) {
	if len(f) != 5 {
		return "", false
	}
	for _, identity := range f[:4] {
		if identity == "" || len(identity) > 1024 {
			return "", false
		}
	}
	if (strings.HasPrefix(f[1], operatorCancelPrefix) || strings.HasPrefix(f[1], "operator-interruption:")) || !validSessionIREvent([]byte(f[4])) || !sessionIRProofBindings([]byte(f[4]), f[0], f[2], f[3], policy.allowProof) {
		return "", false
	}
	if canonical.EventHasInputAttachments([]byte(f[4])) && !policy.allowInput {
		return "", false
	}
	if canonical.EventHasToolSources([]byte(f[4])) && !policy.allowToolSource {
		return "", false
	}
	var eventKind struct {
		Kind string `json:"kind"`
	}
	if json.Unmarshal([]byte(f[4]), &eventKind) != nil {
		return "", false
	}
	var top map[string]json.RawMessage
	if json.Unmarshal([]byte(f[4]), &top) != nil {
		return "", false
	}
	if _, present := top["native_owner"]; present && !policy.allowNativeOwner {
		return "", false
	}
	if _, present := top["partial"]; present && !policy.allowNativeOwner {
		return "", false
	}
	if eventKind.Kind == "tool_interruption" && !policy.allowInterruption {
		return "", false
	}
	if eventKind.Kind == "history" && !policy.allowImport {
		var e struct {
			Kind    string                 `json:"kind"`
			Payload canonical.HistoryEvent `json:"payload"`
		}
		if json.Unmarshal([]byte(f[4]), &e) != nil {
			return "", false
		}
		if e.Payload.Phase == "import_report" || e.Payload.Phase == "archive" || e.Payload.Phase == "message_fragment" {
			return "", false
		}
	}
	return eventKind.Kind, true
}

func sessionIRAppendWithPolicy(ctx context.Context, q store.Queryer, f []string, policy sessionIRAppendPolicy) (uint32, []string, error) {
	kind, valid := sessionIRAppendInputValid(f, policy)
	if !valid {
		return store.StatusInvalid, nil, nil
	}

	var locked string
	if err := q.QueryRow(ctx, sessionIRLockSQL, f[0]).Scan(&locked); err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, nil, nil
		}
		return 0, nil, err
	}
	if locked != f[3] {
		return store.StatusInvalid, nil, nil
	}

	var sequence int64
	var turn, actor, payload string
	err := q.QueryRow(ctx, sessionIRExistingSQL, f[0], f[1]).Scan(&sequence, &turn, &actor, &payload)
	if err == nil {
		if turn != f[2] || actor != f[3] || payload != f[4] {
			return store.StatusInvalid, nil, nil
		}
		return store.StatusOK, []string{strconv.FormatInt(sequence, 10)}, nil
	}
	if !store.IsNoRows(err) {
		return 0, nil, err
	}
	if kind == "history" && !policy.allowInput {
		var event struct {
			Kind    string                 `json:"kind"`
			Payload canonical.HistoryEvent `json:"payload"`
		}
		if !canonical.Decode([]byte(f[4]), &event) {
			return store.StatusInvalid, nil, nil
		}
		if event.Payload.Phase == "message" || event.Payload.Phase == "message_fragment" || event.Payload.Phase == "commit" {
			allowed, err := ordinaryInputHistoryAllowed(ctx, q, f[0], event.Payload.Scope)
			if err != nil {
				return 0, nil, err
			}
			if !allowed {
				return store.StatusInvalid, nil, nil
			}
		}
	}
	if kind == "message" && !policy.allowInput {
		var event struct {
			MessageID string `json:"message_id"`
		}
		if json.Unmarshal([]byte(f[4]), &event) != nil {
			return store.StatusInvalid, nil, nil
		}
		var attached bool
		if err := q.QueryRow(ctx, originalInputMessageSQL, f[0], f[2], event.MessageID).Scan(&attached); err != nil {
			return 0, nil, err
		}
		if attached {
			return store.StatusInvalid, nil, nil
		}
	}
	fenced, fenceErr := nativeRecoveryFenced(ctx, q, f[0], f[2])
	if fenceErr != nil {
		return 0, nil, fenceErr
	}
	if fenced {
		return store.StatusInvalid, nil, nil
	}
	if err = q.QueryRow(ctx, sessionIRInsertSQL, f[0], f[1], f[2], f[3], f[4]).Scan(&sequence); err != nil {
		return 0, nil, err
	}
	if err = enqueueLearningProjection(ctx, q, f, sequence); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{strconv.FormatInt(sequence, 10)}, nil
}

func sessionIRPage(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	after, err := strconv.ParseInt(f[1], 10, 64)
	limit, limitErr := strconv.Atoi(f[2])
	if f[0] == "" || len(f[0]) > 1024 || err != nil || after < 0 || strconv.FormatInt(after, 10) != f[1] || limitErr != nil || limit < 1 || limit > 128 || f[3] == "" || len(f[3]) > 1024 {
		return store.StatusInvalid, nil, nil
	}
	rows, err := q.Query(ctx, sessionIRPageSQL, f[0], after, limit, f[3])
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	events := make([]json.RawMessage, 0)
	total := 2
	for rows.Next() {
		var sequence int64
		var eventID, turnID, actor, payload string
		if err := rows.Scan(&sequence, &eventID, &turnID, &actor, &payload); err != nil {
			return 0, nil, err
		}
		envelope := struct {
			Version   int             `json:"version"`
			SessionID string          `json:"session_id"`
			Sequence  string          `json:"sequence"`
			EventID   string          `json:"event_id"`
			TurnID    string          `json:"turn_id"`
			Actor     string          `json:"actor"`
			Event     json.RawMessage `json:"event"`
		}{1, f[0], strconv.FormatInt(sequence, 10), eventID, turnID, actor, json.RawMessage(payload)}
		encoded, err := encodeSessionIR(envelope)
		if err != nil {
			return 0, nil, err
		}
		if total+len(encoded)+1 > 3<<20 {
			if len(events) == 0 {
				return 0, nil, fmt.Errorf("canonical session event exceeds replay page budget")
			}
			break
		}
		events = append(events, encoded)
		total += len(encoded) + 1
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	encoded, err := encodeSessionIR(events)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{string(encoded)}, nil
}
