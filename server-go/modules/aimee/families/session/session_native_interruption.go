package session

import (
	"context"
	"encoding/json"
	"fmt"
	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"sort"
)

type interruptionEventEnvelope struct {
	Kind      string                          `json:"kind"`
	MessageID string                          `json:"message_id"`
	Role      string                          `json:"role"`
	Payload   json.RawMessage                 `json:"payload"`
	Owner     *canonical.NativeExecutionOwner `json:"native_owner,omitempty"`
	Partial   json.RawMessage                 `json:"partial,omitempty"`
}

// Final snapshots replace earlier snapshots of the same message. Assistant
// TURN_START fixes first-observation order when a tool result arrives before
// the final assistant snapshot. No missing delta manufactures a call.
type interruptionObservation struct {
	Source   canonical.ToolInterruptionSource
	Event    json.RawMessage
	Order    uint64
	envelope *interruptionEventEnvelope // populated when already validated by scanInterruptionObservations
}

func scanInterruptionObservations(ctx context.Context, q store.Queryer, session, turn string, visit func(canonical.ToolInterruptionSource, []byte, *interruptionEventEnvelope) error) ([]interruptionObservation, error) {
	var observed []interruptionObservation
	bytes := 0
	last := "0"
	for {
		// Eight <=1 MiB canonical events plus row metadata fit the SQL
		// transport frame. Page before transport, not after decoding its reply.
		rows, err := q.Query(ctx, `SELECT sequence::text,event_id,actor,payload FROM session_ir_events WHERE session_id=$1 AND turn_id=$2 AND sequence>$3::bigint AND (payload::jsonb->>'kind'='message' OR (payload::jsonb->>'kind'='delta' AND payload::jsonb->'payload'->>'type'='TURN_START')) ORDER BY session_ir_events.sequence LIMIT 8`, session, turn, last)
		if err != nil {
			return nil, err
		}
		pageCount := 0
		err = func() error {
			defer rows.Close()
			for rows.Next() {
				source := canonical.ToolInterruptionSource{Session: session, Turn: turn}
				var raw string
				if err := rows.Scan(&source.Sequence, &source.EventID, &source.Actor, &raw); err != nil {
					return err
				}
				last = source.Sequence
				pageCount++
				bytes += len(raw)
				if bytes > 16<<20 || len(observed) >= 4096 {
					return fmt.Errorf("interruption source capacity exceeded")
				}
				rawBytes := []byte(raw)
				var env interruptionEventEnvelope
				if json.Unmarshal(rawBytes, &env) != nil {
					return fmt.Errorf("invalid interruption source envelope")
				}
				if err := visit(source, rawBytes, &env); err != nil {
					return err
				}
				observed = append(observed, interruptionObservation{
					Source:   source,
					Event:    json.RawMessage(rawBytes),
					Order:    uint64(len(observed) + 1),
					envelope: &env,
				})
			}
			return rows.Err()
		}()
		if err != nil {
			return nil, err
		}
		if pageCount < 8 {
			break
		}
	}
	return observed, nil
}

func nativeUnansweredCalls(observations []interruptionObservation) ([]canonical.ToolInterruptionSource, error) {
	type finalEntry struct {
		obs    interruptionObservation
		blocks []canonical.Block
		role   string
	}
	final := map[string]finalEntry{}
	first := map[string]uint64{}
	protected := map[string]nativeOwnedMessage{}
	firstCalls := map[string]map[int]canonical.ToolInterruptionSource{}
	for _, o := range observations {
		var e interruptionEventEnvelope
		if o.envelope != nil {
			if !canonical.ValidSessionEvent(o.Event) {
				return nil, fmt.Errorf("invalid native interruption source")
			}
			e = *o.envelope
		} else if !canonical.DecodeValidSessionEvent(o.Event, &e) {
			return nil, fmt.Errorf("invalid native interruption source")
		}
		if e.Kind == "delta" && e.Role == "assistant" {
			var d struct {
				Type string `json:"type"`
			}
			if json.Unmarshal(e.Payload, &d) == nil && d.Type == "TURN_START" {
				if _, ok := first[e.MessageID]; !ok {
					first[e.MessageID] = o.Order
				}
			}
		}
		if e.Kind != "message" {
			continue
		}
		// ValidSessionEvent already validates every message block and payload field.
		if e.MessageID == "" {
			return nil, fmt.Errorf("invalid native interruption message")
		}
		var payload canonical.Message
		if json.Unmarshal(e.Payload, &payload) != nil {
			return nil, fmt.Errorf("invalid message provenance")
		}
		owned := nativeOwnedMessage{
			Kind:      e.Kind,
			MessageID: e.MessageID,
			Payload:   payload,
			Owner:     e.Owner,
			Partial:   e.Partial,
		}
		if previous, exists := protected[e.MessageID]; exists {
			if !nativeSnapshotExtends(previous, owned) {
				return nil, fmt.Errorf("protected native snapshot replaced")
			}
		}
		if owned.Owner != nil {
			protected[e.MessageID] = owned
			if firstCalls[e.MessageID] == nil {
				firstCalls[e.MessageID] = map[int]canonical.ToolInterruptionSource{}
			}
			for index, block := range owned.Payload.Blocks {
				if block.Type == "tool_use" {
					if _, exists := firstCalls[e.MessageID][index]; !exists {
						ref := o.Source
						ref.MessageID = e.MessageID
						ref.BlockIndex = index
						ref.ToolID = block.ToolID
						ref.Name = block.Name
						firstCalls[e.MessageID][index] = ref
					}
				}
			}
		}
		previous, seen := final[e.MessageID]
		if seen {
			o.Order = previous.obs.Order
		} else if n, ok := first[e.MessageID]; ok {
			o.Order = n
		}
		o.Source.MessageID = e.MessageID
		final[e.MessageID] = finalEntry{obs: o, blocks: payload.Blocks, role: payload.Role}
	}
	ordered := make([]finalEntry, 0, len(final))
	for _, v := range final {
		ordered = append(ordered, v)
	}
	sort.Slice(ordered, func(i, j int) bool { return ordered[i].obs.Order < ordered[j].obs.Order })
	var pending, unanswered []canonical.ToolInterruptionSource
	for _, entry := range ordered {
		o := entry.obs
		hasResult := false
		for _, b := range entry.blocks {
			hasResult = hasResult || b.Type == "tool_result"
		}
		if !hasResult {
			unanswered = append(unanswered, pending...)
			pending = nil
		}
		for _, b := range entry.blocks {
			if b.Type != "tool_result" {
				continue
			}
			matched := -1
			for i, p := range pending {
				if p.ToolID == b.ToolID {
					matched = i
					break
				}
			}
			if matched < 0 {
				return nil, fmt.Errorf("orphan native tool result requires separate reconciliation")
			}
			pending = append(pending[:matched], pending[matched+1:]...)
		}
		for index, b := range entry.blocks {
			if b.Type != "tool_use" {
				continue
			}
			if entry.role != "assistant" {
				return nil, fmt.Errorf("non-assistant native call source")
			}
			for _, p := range pending {
				if p.ToolID == b.ToolID {
					return nil, fmt.Errorf("ambiguous native tool call identity")
				}
			}
			source := o.Source
			if first, ok := firstCalls[o.Source.MessageID][index]; ok {
				source = first
			}
			source.BlockIndex = index
			source.ToolID = b.ToolID
			source.Name = b.Name
			pending = append(pending, source)
		}
	}
	unanswered = append(unanswered, pending...)
	if len(unanswered) > 128 {
		return nil, fmt.Errorf("native interrupted calls exceed bounded receipt capacity")
	}
	return unanswered, nil
}

func nativeInterruptionSources(ctx context.Context, q store.Queryer, v nativeReservation) ([]canonical.ToolInterruptionSource, error) {
	ownedSources := map[string]bool{}
	expected := canonical.NativeExecutionOwner{Version: 1, Harness: v.Harness, ToolInterruptionOwner: canonical.ToolInterruptionOwner{Owner: v.Owner, Binding: v.Binding, Epoch: v.Epoch, Containment: v.Containment}}
	observed, err := scanInterruptionObservations(ctx, q, v.Session, v.Turn, func(source canonical.ToolInterruptionSource, _ []byte, env *interruptionEventEnvelope) error {
		if source.Actor != v.Actor {
			return fmt.Errorf("foreign native tool source actor")
		}
		if env.Kind == "message" && env.Owner != nil {
			ownedSources[source.Sequence] = *env.Owner == expected
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	calls, err := nativeUnansweredCalls(observed)
	if err != nil {
		return nil, err
	}
	ownedCalls := make([]canonical.ToolInterruptionSource, 0, len(calls))
	for _, call := range calls {
		if ownedSources[call.Sequence] {
			ownedCalls = append(ownedCalls, call)
		}
	}
	return ownedCalls, nil
}

func nativeRecordInterruptions(ctx context.Context, q store.Queryer, v nativeReservation, terminal string) error {
	sources, err := nativeInterruptionSources(ctx, q, v)
	if err != nil {
		return err
	}
	for _, source := range sources {
		receipt := canonical.ToolInterruption{Version: 1, Source: source, Owner: canonical.ToolInterruptionOwner{Owner: v.Owner, Binding: v.Binding, Epoch: v.Epoch, Containment: v.Containment}, Terminal: terminal, Outcome: "unknown", Retry: "explicit_permission_required"}
		raw, err := json.Marshal(struct {
			Kind    string                     `json:"kind"`
			Payload canonical.ToolInterruption `json:"payload"`
		}{"tool_interruption", receipt})
		if err != nil {
			return err
		}
		id := fmt.Sprintf("native-interruption:%s:%s:%d", v.Owner, source.Sequence, source.BlockIndex)
		status, _, err := sessionIRAppendWithPolicy(ctx, q, []string{v.Session, id, v.Turn, v.Actor, string(raw)}, sessionIRAppendPolicy{allowInterruption: true})
		if err != nil {
			return err
		}
		if status != store.StatusOK {
			return fmt.Errorf("native interruption receipt append refused")
		}
	}
	return nil
}

type nativeHistorySource struct {
	Index  int
	Source canonical.ToolInterruptionSource
	Owner  *canonical.NativeExecutionOwner
	Blocks map[int]bool
	Calls  map[int]canonical.Block
}

func projectNativeInterruptions(history []json.RawMessage, sources map[string]nativeHistorySource, terminals map[string]string, receipts []struct {
	ID      string
	Receipt canonical.ToolInterruption
}, operatorTerminals ...map[string]string) ([]json.RawMessage, error) {
	grouped := map[int][]json.RawMessage{}
	seen := map[string]bool{}
	for _, entry := range receipts {
		r := entry.Receipt
		s := r.Source
		source, ok := sources[s.Sequence]
		ref := source.Source
		ownerValid := source.Owner != nil && source.Owner.ToolInterruptionOwner == r.Owner
		if r.Owner.OperatorCancel != "" {
			ownerValid = source.Owner == nil && len(operatorTerminals) == 1 && operatorTerminals[0][s.Turn] == r.Terminal && r.Owner.OperatorCancel == operatorCancelPrefix+s.Turn
		}
		if !ok || ref.Session != s.Session || ref.Turn != s.Turn || ref.EventID != s.EventID || ref.Actor != s.Actor || ref.MessageID != s.MessageID || !ownerValid || !source.Blocks[s.BlockIndex] || terminals[s.Turn] != r.Terminal {
			return nil, fmt.Errorf("interrupted call immutable source missing")
		}
		if source.Index < 0 {
			// A checkpoint may retain a previously host-projected unknown
			// result. Its marker is only a reference: original owned source and
			// terminal above still supply authority, never checkpoint content.
			found := false
			var pending *canonical.Block
			for _, raw := range history {
				var m canonical.Message
				if !canonical.Decode(raw, &m) {
					return nil, fmt.Errorf("invalid checkpoint message")
				}
				for _, b := range m.Blocks {
					if b.ToolID == s.ToolID && b.Type == "tool_use" {
						copy := b
						pending = &copy
					}
					if b.Type == "tool_result" && b.Context != nil && b.Context.RevisionDomain == canonical.ToolInterruptionDomain && b.Context.RevisionScope == entry.ID {
						var warning string
						expected, exists := source.Calls[s.BlockIndex]
						if found || pending == nil || !exists || !sameNativeCall(*pending, expected) || b.ToolID != s.ToolID || b.IsError == nil || !*b.IsError || json.Unmarshal(b.Content, &warning) != nil || warning != canonical.ToolInterruptionText {
							return nil, fmt.Errorf("checkpoint interruption provenance mismatch")
						}
						found = true
					}
					if b.ToolID == s.ToolID && b.Type == "tool_result" {
						pending = nil
					}
				}
			}
			if r.Owner.OperatorCancel != "" && pending != nil && !found {
				return nil, fmt.Errorf("operator checkpoint retains an unresolved call without its unknown diagnostic")
			}
			continue // omitted observations remain durable permission fences.
		}
		var message canonical.Message
		if !canonical.Decode(history[source.Index], &message) || message.Role != "assistant" || s.BlockIndex >= len(message.Blocks) {
			return nil, fmt.Errorf("interrupted call source block missing")
		}
		block := message.Blocks[s.BlockIndex]
		key := fmt.Sprintf("%s:%d", s.Sequence, s.BlockIndex)
		if block.Type != "tool_use" || block.ToolID != s.ToolID || block.Name != s.Name || seen[key] {
			return nil, fmt.Errorf("interrupted call source block mismatch")
		}
		seen[key] = true
		projected, err := canonical.InterruptionMessageJSON(r, entry.ID)
		if err != nil {
			return nil, err
		}
		var messageWire struct {
			Role   string            `json:"role"`
			Blocks []json.RawMessage `json:"blocks"`
		}
		if !canonical.ValidMessage(projected) || !canonical.Decode(projected, &messageWire) {
			return nil, fmt.Errorf("invalid generated interruption message")
		}
		grouped[source.Index] = append(grouped[source.Index], messageWire.Blocks...)
	}
	out := make([]json.RawMessage, 0, len(history)+len(grouped))
	for i, message := range history {
		out = append(out, message)
		if blocks := grouped[i]; len(blocks) > 0 {
			raw, err := json.Marshal(struct {
				Role   string            `json:"role"`
				Blocks []json.RawMessage `json:"blocks"`
			}{"tool", blocks})
			if err != nil {
				return nil, err
			}
			out = append(out, raw)
		}
	}
	return out, nil
}

const opSessionNativeHistory uint32 = 45

// Only a host consumer may receive the admission sidecar. Ordinary history
// remains a display/context projection and does not grant tool execution.
func sessionNativeHistory(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if len(f) != 4 || f[0] == "" || f[1] == "" || (f[2] != "completed" && f[2] != "running") || len(f[3]) > 128 {
		return store.StatusInvalid, nil, nil
	}
	status, err := nativeOwnerLock(ctx, q, f[0], f[1])
	if err != nil || status != store.StatusOK {
		return status, nil, err
	}
	var cells []string
	if f[2] == "running" {
		status, cells, err = sessionIRRunningHistoryLoad(ctx, q, []string{f[1], f[0], f[3]})
	} else {
		status, cells, err = sessionIRHistoryLoad(ctx, q, []string{f[1], "primary", f[0], f[3]})
	}
	if err != nil {
		return 0, nil, err
	}
	if status == store.StatusMissing && f[2] == "completed" {
		cells = []string{"[]"}
		status = store.StatusOK
	}
	if status != store.StatusOK || len(cells) != 1 {
		return status, nil, nil
	}
	var messages []canonical.Message
	if !canonical.Decode([]byte(cells[0]), &messages) {
		return 0, nil, fmt.Errorf("invalid native admission history")
	}
	wanted := map[string]bool{}
	for _, m := range messages {
		for _, b := range m.Blocks {
			if b.Context != nil && b.Context.RevisionDomain == canonical.ToolInterruptionDomain {
				wanted[b.Context.RevisionScope] = true
			}
		}
	}
	rows, err := q.Query(ctx, `SELECT event_id FROM session_ir_events WHERE session_id=$1 AND actor=$2 AND payload::jsonb->>'kind'='tool_interruption' ORDER BY session_ir_events.sequence LIMIT 4097`, f[1], f[0])
	if err != nil {
		return 0, nil, err
	}
	for rows.Next() {
		var id string
		if err := rows.Scan(&id); err != nil {
			rows.Close()
			return 0, nil, err
		}
		wanted[id] = true
	}
	err = rows.Err()
	rows.Close()
	if err != nil {
		return 0, nil, err
	}
	type entry struct {
		ID      string                     `json:"event_id"`
		Receipt canonical.ToolInterruption `json:"receipt"`
		Call    json.RawMessage            `json:"call"`
	}
	if len(wanted) > 4096 {
		return 0, nil, fmt.Errorf("native interruption sidecar capacity exceeded")
	}
	receipts := make([]entry, 0, len(wanted))
	operatorCalls := map[string][]canonical.ToolInterruptionSource{}
	if len(wanted) > 0 {
		wantedIDs := make([]string, 0, len(wanted))
		for id := range wanted {
			wantedIDs = append(wantedIDs, id)
		}
		wantedJSON, err := json.Marshal(wantedIDs)
		if err != nil {
			return 0, nil, err
		}
		type interruptionRow struct {
			id      string
			payload canonical.ToolInterruption
		}
		parsedInterruptions := make([]interruptionRow, 0, len(wanted))
		srcEventSet := map[string]struct{}{}
		irRows, err := q.Query(ctx, `SELECT event_id,payload,actor FROM session_ir_events WHERE session_id=$1 AND event_id IN (SELECT jsonb_array_elements_text($2::jsonb))`, f[1], string(wantedJSON))
		if err != nil {
			return 0, nil, err
		}
		foundInterruptions := map[string]bool{}
		for irRows.Next() {
			var id, raw, actor string
			if err := irRows.Scan(&id, &raw, &actor); err != nil {
				irRows.Close()
				return 0, nil, err
			}
			var e struct {
				Kind    string                     `json:"kind"`
				Payload canonical.ToolInterruption `json:"payload"`
			}
			if actor != f[0] || !canonical.DecodeValidSessionEvent([]byte(raw), &e) || e.Kind != "tool_interruption" || e.Payload.Source.Session != f[1] || e.Payload.Source.Actor != f[0] {
				irRows.Close()
				return 0, nil, fmt.Errorf("invalid native interruption authority")
			}
			foundInterruptions[id] = true
			parsedInterruptions = append(parsedInterruptions, interruptionRow{id: id, payload: e.Payload})
			srcEventSet[e.Payload.Source.EventID] = struct{}{}
		}
		irErr := irRows.Err()
		irRows.Close()
		if irErr != nil {
			return 0, nil, irErr
		}
		if len(foundInterruptions) != len(wanted) {
			return 0, nil, fmt.Errorf("native interruption event disappeared")
		}

		srcIDs := make([]string, 0, len(srcEventSet))
		for sid := range srcEventSet {
			srcIDs = append(srcIDs, sid)
		}
		srcJSON, err := json.Marshal(srcIDs)
		if err != nil {
			return 0, nil, err
		}
		type srcKey struct {
			seq     string
			eventID string
			turnID  string
		}
		originals := map[srcKey]string{}
		srcRows, err := q.Query(ctx, `SELECT sequence::text,event_id,turn_id,payload FROM session_ir_events WHERE session_id=$1 AND actor=$2 AND event_id IN (SELECT jsonb_array_elements_text($3::jsonb))`, f[1], f[0], string(srcJSON))
		if err != nil {
			return 0, nil, err
		}
		for srcRows.Next() {
			var seq, eid, tid, payload string
			if err := srcRows.Scan(&seq, &eid, &tid, &payload); err != nil {
				srcRows.Close()
				return 0, nil, err
			}
			originals[srcKey{seq: seq, eventID: eid, turnID: tid}] = payload
		}
		srcErr := srcRows.Err()
		srcRows.Close()
		if srcErr != nil {
			return 0, nil, srcErr
		}

		for _, item := range parsedInterruptions {
			id := item.id
			ePayload := item.payload
			original, ok := originals[srcKey{seq: ePayload.Source.Sequence, eventID: ePayload.Source.EventID, turnID: ePayload.Source.Turn}]
			if !ok {
				return 0, nil, fmt.Errorf("native interruption call source disappeared")
			}
			var sourceMessage struct {
				Kind      string                          `json:"kind"`
				MessageID string                          `json:"message_id"`
				Role      string                          `json:"role,omitempty"`
				Payload   json.RawMessage                 `json:"payload"`
				Owner     *canonical.NativeExecutionOwner `json:"native_owner,omitempty"`
				Partial   json.RawMessage                 `json:"partial,omitempty"`
			}
			var body canonical.Message
			if !canonical.Decode([]byte(original), &sourceMessage) || sourceMessage.Kind != "message" || sourceMessage.MessageID != ePayload.Source.MessageID || !canonical.Decode(sourceMessage.Payload, &body) || body.Role != "assistant" || ePayload.Source.BlockIndex >= len(body.Blocks) {
				return 0, nil, fmt.Errorf("native interruption call source disappeared")
			}
			operator := ePayload.Owner.OperatorCancel != ""
			if operator {
				if sourceMessage.Owner != nil || id != fmt.Sprintf("operator-interruption:%s:%s:%d", ePayload.Source.Turn, ePayload.Source.Sequence, ePayload.Source.BlockIndex) {
					return 0, nil, fmt.Errorf("operator interruption source is not an API call")
				}
				if err := operatorReceiptAuthority(ctx, q, ePayload); err != nil {
					return 0, nil, err
				}
				calls, seen := operatorCalls[ePayload.Source.Turn]
				if !seen {
					var err error
					calls, err = operatorInterruptionSources(ctx, q, f[1], ePayload.Source.Turn, f[0])
					if err != nil {
						return 0, nil, err
					}
					operatorCalls[ePayload.Source.Turn] = calls
				}
				found := false
				for _, call := range calls {
					found = found || call == ePayload.Source
				}
				if !found {
					return 0, nil, fmt.Errorf("operator interruption no longer identifies an unanswered call")
				}
			} else if sourceMessage.Owner == nil || sourceMessage.Owner.ToolInterruptionOwner != ePayload.Owner {
				return 0, nil, fmt.Errorf("native interruption source owner disappeared")
			}
			block := body.Blocks[ePayload.Source.BlockIndex]
			if block.Type != "tool_use" || block.ToolID != ePayload.Source.ToolID || block.Name != ePayload.Source.Name {
				return 0, nil, fmt.Errorf("interruption call identity changed")
			}
			var sourceBlocks struct {
				Blocks []json.RawMessage `json:"blocks"`
			}
			if json.Unmarshal(sourceMessage.Payload, &sourceBlocks) != nil {
				return 0, nil, fmt.Errorf("native interruption source blocks unavailable")
			}
			receipts = append(receipts, entry{id, ePayload, sourceBlocks.Blocks[ePayload.Source.BlockIndex]})
		}
	}
	sort.Slice(receipts, func(i, j int) bool { return receipts[i].ID < receipts[j].ID })
	raw, err := json.Marshal(struct {
		Messages      json.RawMessage `json:"messages"`
		Interruptions []entry         `json:"interruptions"`
	}{json.RawMessage(cells[0]), receipts})
	if len(raw) > 16<<20 {
		return 0, nil, fmt.Errorf("native history sidecar exceeds bounded response")
	}
	return store.StatusOK, []string{string(raw)}, err
}
