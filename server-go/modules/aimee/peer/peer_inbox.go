package peer

// ---- the inbox -----------------------------------------------------------

// Inbox returns a copy of the messages waiting for a session, without removing
// any.
func (r *Registry) Inbox(sessionID string) []Message {
	r.mu.Lock()
	defer r.mu.Unlock()
	s, ok := r.sessions[sessionID]
	if !ok {
		return nil
	}
	out := make([]Message, len(s.inbox))
	copy(out, s.inbox)
	return out
}

// Len reports how many messages are waiting.
func (r *Registry) Len(sessionID string) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	if s, ok := r.sessions[sessionID]; ok {
		return len(s.inbox)
	}
	return 0
}

// Dropped reports how many messages were refused because the inbox was full.
// An overflow is always counted, so a peer that stopped being heard is
// diagnosable rather than invisible.
func (r *Registry) Dropped(sessionID string) uint64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	if s, ok := r.sessions[sessionID]; ok {
		return s.dropped
	}
	return 0
}

// Drain removes up to max messages FIFO and reports how many remain.
//
// The remaining count is the point. A reply carrying only rows cannot tell
// "that was all of it" from "that was the first max of more", and a caller that
// drains once and assumes empty is then wrong in a way nothing corrects: it
// stops asking. Complete and capped are two facts, and one length cannot carry
// both. The count is computed under the same lock as the removal, so it cannot
// be raced by a delivery arriving between the two.
//
// In-process callers can follow up with Len; a caller across the bus cannot
// cheaply, which is why the count travels with the rows.
func (r *Registry) Drain(sessionID string, max int) ([]Message, int) {
	if max <= 0 {
		return nil, r.Len(sessionID)
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	s, ok := r.sessions[sessionID]
	if !ok || len(s.inbox) == 0 {
		return nil, 0
	}
	if max > len(s.inbox) {
		max = len(s.inbox)
	}
	out := make([]Message, max)
	copy(out, s.inbox[:max])
	s.inbox = append(s.inbox[:0], s.inbox[max:]...)
	remaining := len(s.inbox)
	s.lastSeen = r.opts.now()
	// An entry kept alive only by a pending inbox is done once it is drained.
	if !s.live() {
		r.dropFromChannelsLocked(sessionID)
		delete(r.sessions, sessionID)
	}
	return out, remaining
}

// Take removes and returns up to max messages, FIFO. This is the receiver's
// point of control: drain at the head of a turn and peer traffic can never
// preempt one already running.
//
// Prefer Drain where the caller needs to know whether anything was left behind.
func (r *Registry) Take(sessionID string, max int) []Message {
	if max <= 0 {
		return nil
	}
	out, _ := r.Drain(sessionID, max)
	return out
}
