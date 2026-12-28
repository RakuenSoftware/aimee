package famutil

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"sort"
	"strconv"
	"strings"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// SessionsListMax bounds paginated session and telemetry list queries.
const SessionsListMax = 256

// SessionIRLockSQL acquires the row-level custody lock on a session before
// reading or appending canonical session IR events.
const SessionIRLockSQL = `SELECT principal FROM server_sessions WHERE id = $1 FOR UPDATE`

// LockSessionOwners locks each session row in stable sorted order to avoid
// deadlocks and verifies that every session belongs to expectedOwner.
func LockSessionOwners(ctx context.Context, q store.Queryer, expectedOwner string, missingStatus uint32, sessionIDs ...string) (uint32, error) {
	sessions := append([]string(nil), sessionIDs...)
	sort.Strings(sessions)
	for _, session := range sessions {
		var owner string
		if err := q.QueryRow(ctx, SessionIRLockSQL, session).Scan(&owner); err != nil {
			if store.IsNoRows(err) {
				return missingStatus, nil
			}
			return 0, err
		}
		if owner != expectedOwner {
			return store.StatusInvalid, nil
		}
	}
	return store.StatusOK, nil
}

// NoteLearningProjectionQueued is noted when an operation queued a learning
// projection, so the delivery worker is told instead of polling the queue.
const NoteLearningProjectionQueued = "learning_projection_queued"

// ExecutionGradeSource identifies a canonical session log event referenced by
// execution grades, delegate experience projections, and delegate observations.
type ExecutionGradeSource struct {
	Kind     string `json:"kind"`
	Session  string `json:"session_id"`
	Turn     string `json:"turn_id"`
	Sequence string `json:"sequence"`
	Event    string `json:"event_id"`
	Actor    string `json:"actor"`
}

// SessionBoundedMax parses a positive list-limit field bounded by SessionsListMax.
func SessionBoundedMax(field string) (int, bool) {
	max, ok := store.Atoi(field)
	if !ok || max <= 0 || max > SessionsListMax {
		return 0, false
	}
	return max, true
}

// EncodeSessionIR serializes canonical session IR JSON without HTML-escaping.
func EncodeSessionIR(value any) ([]byte, error) {
	var buffer bytes.Buffer
	encoder := json.NewEncoder(&buffer)
	encoder.SetEscapeHTML(false)
	if err := encoder.Encode(value); err != nil {
		return nil, err
	}
	return bytes.TrimSuffix(buffer.Bytes(), []byte("\n")), nil
}

// ValidExperienceSource validates an ExecutionGradeSource against principal.
func ValidExperienceSource(source ExecutionGradeSource, principal string) bool {
	sequence, err := strconv.ParseInt(source.Sequence, 10, 64)
	if err != nil || sequence <= 0 || strconv.FormatInt(sequence, 10) != source.Sequence || source.Kind != "canonical_session_log" || source.Actor != principal {
		return false
	}
	for _, s := range []string{source.Session, source.Turn, source.Event, source.Actor} {
		if s == "" || len(s) > 600 || strings.ContainsRune(s, 0) {
			return false
		}
	}
	return true
}

// DecodeExperienceChild decodes a running child_execution event with learning binding.
func DecodeExperienceChild(raw string) (canonical.ChildExecutionPayload, bool) {
	var event struct {
		Kind    string                          `json:"kind"`
		Payload canonical.ChildExecutionPayload `json:"payload"`
	}
	if !canonical.DecodeValidSessionEvent([]byte(raw), &event) || event.Kind != "child_execution" || event.Payload.Status != "running" || event.Payload.LearningBinding == nil {
		return canonical.ChildExecutionPayload{}, false
	}
	return event.Payload, true
}

// ValidDelegateChildIdentity checks the durable producer identity of a child session.
func ValidDelegateChildIdentity(parent string, child canonical.ChildExecutionPayload) bool {
	if child.LearningBinding == nil {
		return false
	}
	digest := sha256.Sum256([]byte(parent + ":" + child.LearningBinding.JobID + ":durable"))
	return child.Session == "delegate-"+hex.EncodeToString(digest[:])
}

// ProjectionEligible reports whether a session IR event is eligible for the learning projection outbox.
func ProjectionEligible(raw string) bool {
	var event struct {
		Kind    string          `json:"kind"`
		Payload json.RawMessage `json:"payload"`
	}
	if !canonical.DecodeValidSessionEvent([]byte(raw), &event) {
		return false
	}
	switch event.Kind {
	case "execution":
		var payload canonical.ExecutionPayload
		return json.Unmarshal(event.Payload, &payload) == nil && payload.Status != "running"
	case "child_execution":
		var payload canonical.ChildExecutionPayload
		return json.Unmarshal(event.Payload, &payload) == nil && payload.Status == "running" && payload.LearningBinding != nil
	default:
		return false
	}
}

// EnqueueLearningProjection inserts an eligible session IR event into the
// learning projection outbox and notifies the delivery worker.
func EnqueueLearningProjection(ctx context.Context, q store.Queryer, f []string, sequence int64) error {
	if !ProjectionEligible(f[4]) {
		return nil
	}
	tag, err := q.Exec(ctx, `INSERT INTO learning_projection_outbox(session_id,sequence,event_id,turn_id,actor) VALUES($1,$2,$3,$4,$5) ON CONFLICT DO NOTHING`, f[0], sequence, f[1], f[2], f[3])
	if err == nil && tag != nil && tag.RowsAffected() > 0 {
		store.Note(ctx, NoteLearningProjectionQueued)
	}
	return err
}
