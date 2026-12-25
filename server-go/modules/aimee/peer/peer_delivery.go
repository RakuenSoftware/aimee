package peer

import (
	"context"
	"errors"
	"sort"
	"strings"
	"time"
)

// ---- delivery ------------------------------------------------------------

// authorized reports whether from may address to. Same-owner peering is
// implicit; crossing owners needs a directed grant. Caller holds the lock.
func (r *Registry) authorized(from, to *session) bool {
	if from.owner == to.owner {
		return true
	}
	return r.grants[[2]string{from.owner, to.owner}]
}

// dropFromChannelsLocked removes a session from every channel it belongs to,
// deleting a channel that empties. Called wherever a session's ENTRY is
// removed: membership pointing at a session that no longer exists would make
// every later ChannelSend report a recipient that can never receive, which is
// the in-memory form of the orphan-row problem the durable inbox has.
// Caller holds the lock.
func (r *Registry) dropFromChannelsLocked(sessionID string) {
	for name, members := range r.channels {
		if !members[sessionID] {
			continue
		}
		delete(members, sessionID)
		if len(members) == 0 {
			delete(r.channels, name)
		}
	}
}

// sortStrings orders a small slice in place. Channel listings are sorted so a
// caller sees a stable answer rather than Go's randomized map order.
func sortStrings(v []string) { sort.Strings(v) }

// waitingLive reports whether a session holds an unexpired wait-for edge.
// Caller holds the lock.
func (r *Registry) waitingLive(s *session) bool {
	if s.waitingOn == "" {
		return false
	}
	if !s.waitingUntil.IsZero() && r.opts.now().After(s.waitingUntil) {
		return false
	}
	return true
}

// setWaiting records a wait-for edge with an expiry. Caller holds the lock.
func (r *Registry) setWaiting(s *session, on string, expiry time.Duration) {
	if expiry <= 0 {
		expiry = DefaultWaitExpiry
	}
	s.waitingOn = on
	s.waitingUntil = r.opts.now().Add(expiry)
}

// clearWaiting drops a session's wait-for edge. Caller holds the lock.
func clearWaiting(s *session) {
	s.waitingOn = ""
	s.waitingUntil = time.Time{}
}

// CancelWait drops a session's wait-for edge explicitly. A caller that gives up
// on an ask should call this rather than let the edge expire, so the path it was
// asking along is immediately askable again.
func (r *Registry) CancelWait(sessionID string) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if s, ok := r.sessions[sessionID]; ok {
		clearWaiting(s)
		r.cond.Broadcast()
	}
}

// closesCycle reports whether adding the wait-for edge from→to would close a
// cycle, by walking the existing edges forward from `to`. Caller holds the lock.
func (r *Registry) closesCycle(from, to string) bool {
	cur := to
	for steps := 0; steps <= len(r.sessions); steps++ {
		if cur == from {
			return true
		}
		s, ok := r.sessions[cur]
		if !ok || !r.waitingLive(s) {
			return false // the chain ends in someone who is not waiting
		}
		cur = s.waitingOn
	}
	// More steps than there are sessions means the walk is going in circles.
	// Refusing is the safe answer: a false positive costs a fallback to Send,
	// a missed one costs two wedged sessions.
	return true
}

type deliverSpec struct {
	text           string
	conversationID string
	correlationID  string
	originSession  string
	hop            int
	isReply        bool
	correlateSelf  bool
}

// deliver stamps an envelope onto to's inbox. Caller holds the lock. The
// returned Message must be handed to notify() after the lock is released.
func (r *Registry) deliver(from, to *session, spec deliverSpec) (Message, error) {
	if !r.authorized(from, to) {
		return Message{}, ErrDenied
	}
	if spec.hop < 0 {
		spec.hop = 0
	}
	if spec.hop >= r.maxHops {
		return Message{}, ErrHopLimit
	}
	if len(to.inbox) >= InboxMax {
		to.dropped++
		return Message{}, ErrInboxFull
	}

	m := Message{
		ID:             r.nextID("pmsg"),
		ConversationID: spec.conversationID,
		// Provenance is read from the sender's own entry, never from an
		// argument — this is what makes the envelope unforgeable.
		FromSession:   from.id,
		FromOwner:     from.owner,
		FromLabel:     from.label,
		OriginSession: spec.originSession,
		Hop:           spec.hop,
		IsReply:       spec.isReply,
		SentAt:        r.opts.now(),
		Text:          spec.text,
	}
	if spec.correlateSelf {
		m.CorrelationID = m.ID
	} else {
		m.CorrelationID = spec.correlationID
	}
	if m.ConversationID == "" {
		m.ConversationID = r.nextID("conv")
	}
	if m.OriginSession == "" {
		m.OriginSession = from.id
	}

	to.inbox = append(to.inbox, m)
	to.lastSeen = r.opts.now()
	r.cond.Broadcast()
	return m, nil
}

// notify runs the live-notification hook outside the lock.
func (r *Registry) notify(sessionID string, m Message) {
	if r.opts.Notify != nil {
		r.opts.Notify(sessionID, m)
	}
}

// SendOptions carry the conversation context of a Send.
type SendOptions struct {
	// ConversationID continues an existing conversation; empty opens a new one.
	ConversationID string
	// Hop is the sender's current hop — 0 for an opener. A session relaying a
	// message it received at hop N passes N+1.
	Hop int
	// ExpectReply makes this send the opening half of an ask: the message
	// becomes its own correlation id and a wait-for edge is recorded, so a peer
	// asking back closes a cycle the registry can see and refuse.
	//
	// The edge is recorded HERE, at send time, rather than by a blocking call,
	// because the bus refuses a 17th concurrent invocation outright
	// (moduleMaxInFlight = 16, no queue). A stage that blocked while waiting for
	// a peer would hold one of those sixteen slots for its whole deadline, and a
	// feature whose normal use is "wait for another agent" would wedge the
	// module — with the 17th caller getting a generic Internal status that reads
	// as a crash rather than as backpressure. So the registry owns the cycle
	// check and the caller owns the waiting.
	ExpectReply bool
	// WaitExpiry bounds how long the wait-for edge survives; zero uses
	// DefaultWaitExpiry. A caller that dies mid-ask must not leave an edge
	// behind forever, or every later ask along that path is refused as a cycle
	// that no longer exists.
	WaitExpiry time.Duration
}

func validateText(text string) error {
	if strings.TrimSpace(text) == "" {
		return ErrBadRequest
	}
	if len(text) > MaxTextBytes {
		return ErrTooLong
	}
	return nil
}

// admit makes a session usable here on the strength of the DIRECTORY, creating
// the local entry that holds this module's own state for it.
//
// Existence is not this module's fact. The local map holds inboxes, labels and
// wait-for edges -- state this module owns -- and a session only appears in it
// once somebody has dealt with that session. Requiring an entry to already be
// there therefore asked the wrong question: it refused a session the directory
// vouches for merely because no message had touched it yet, which is the
// "registry only holds what it has SEEN" hazard the Options comment warns about,
// reaching the delivery path.
//
// With no directory this cannot admit anything, and says so: ErrNoDirectory
// rather than a verdict about the session.
func (r *Registry) admit(sessionID string) (*session, error) {
	r.mu.Lock()
	if s, ok := r.sessions[sessionID]; ok {
		r.mu.Unlock()
		return s, nil
	}
	full := len(r.sessions) >= SessionsMax
	r.mu.Unlock()

	// Asked OUTSIDE the lock: the directory may be a bus call to db1, and
	// holding the registry lock across it would stall every other peer while a
	// remote store is slow.
	owner, err := r.Owner(sessionID)
	if err != nil {
		return nil, err
	}
	if full {
		return nil, ErrRegistryFull
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	// Re-checked: another caller may have admitted it while the lock was down.
	if s, ok := r.sessions[sessionID]; ok {
		return s, nil
	}
	if len(r.sessions) >= SessionsMax {
		return nil, ErrRegistryFull
	}
	s := &session{id: sessionID, owner: owner, surface: "directory", lastSeen: r.opts.now()}
	r.sessions[sessionID] = s
	return s, nil
}

// Send delivers a message and returns immediately. It never takes the
// receiver's turn: the message waits in the inbox until the receiver drains it,
// so a turn in flight is neither interrupted nor raced.
func (r *Registry) Send(from, to, text string, opts SendOptions) (Message, error) {
	if from == "" || to == "" {
		return Message{}, ErrBadRequest
	}
	if from == to {
		// A trivial self-feeding loop the hop ceiling would only bound after
		// wasting turns. Refuse it outright.
		return Message{}, ErrSelf
	}
	if err := validateText(text); err != nil {
		return Message{}, err
	}

	// Admitted before the lock is taken, because admission may consult the
	// directory. The sender's failure is reported as ErrUnknownSender and the
	// recipient's as whatever the directory said, so "I do not know you" stays
	// distinct from "there is no such peer" and from "the directory is down".
	if _, err := r.admit(from); err != nil {
		if errors.Is(err, ErrNoPeer) {
			return Message{}, ErrUnknownSender
		}
		return Message{}, err
	}
	if _, err := r.admit(to); err != nil {
		return Message{}, err
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return Message{}, ErrShutdown
	}
	fromS, ok := r.sessions[from]
	if !ok {
		r.mu.Unlock()
		return Message{}, ErrUnknownSender
	}
	toS, ok := r.sessions[to]
	if !ok {
		r.mu.Unlock()
		return Message{}, ErrNoPeer
	}
	// An expecting send is the opening half of an ask, so it takes the same
	// cycle check a blocking ask would have taken — the check belongs with the
	// state, not with whoever happens to be waiting.
	if opts.ExpectReply && r.closesCycle(from, to) {
		r.mu.Unlock()
		return Message{}, ErrCycle
	}
	m, err := r.deliver(fromS, toS, deliverSpec{
		text: text, conversationID: opts.ConversationID, hop: opts.Hop,
		correlateSelf: opts.ExpectReply,
	})
	if err == nil && opts.ExpectReply {
		r.setWaiting(fromS, to, opts.WaitExpiry)
	}
	r.mu.Unlock()
	if err != nil {
		return Message{}, err
	}
	r.notify(to, m)
	return m, nil
}

// Reply answers a message taken from an inbox, routing back to its sender with
// its correlation and conversation ids at the next hop — so a waiting Ask wakes
// and a ping-pong still burns the hop budget.
func (r *Registry) Reply(from string, to Message, text string) (Message, error) {
	if from == "" || to.FromSession == "" {
		return Message{}, ErrBadRequest
	}
	if from == to.FromSession {
		return Message{}, ErrSelf
	}
	if err := validateText(text); err != nil {
		return Message{}, err
	}
	corr := to.CorrelationID
	if corr == "" {
		corr = to.ID
	}

	// Admitted for the same reason Send is: a reply is the second half of a
	// conversation, and refusing it because no local entry exists yet would
	// leave an ask answerable only by a session that had already been messaged.
	if _, err := r.admit(from); err != nil {
		if errors.Is(err, ErrNoPeer) {
			return Message{}, ErrUnknownSender
		}
		return Message{}, err
	}
	if _, err := r.admit(to.FromSession); err != nil {
		return Message{}, err
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return Message{}, ErrShutdown
	}
	fromS, ok := r.sessions[from]
	if !ok {
		r.mu.Unlock()
		return Message{}, ErrUnknownSender
	}
	toS, ok := r.sessions[to.FromSession]
	if !ok {
		r.mu.Unlock()
		return Message{}, ErrNoPeer
	}
	m, err := r.deliver(fromS, toS, deliverSpec{
		text:           text,
		conversationID: to.ConversationID,
		correlationID:  corr,
		originSession:  to.OriginSession,
		hop:            to.Hop + 1,
		isReply:        true,
	})
	r.mu.Unlock()
	if err != nil {
		return Message{}, err
	}
	r.notify(to.FromSession, m)
	return m, nil
}

// Ask sends a question and waits for the peer's correlated reply, bounded by
// ctx. It never takes the peer's turn lock — it waits on its OWN inbox — so an
// ask cannot wedge a peer that is busy serving its own operator.
//
// An ask that would close a cycle in the wait-for graph is refused immediately
// with ErrCycle rather than blocking. The caller can fall back to Send, which
// never blocks and so can never cycle.
//
// ON TIMEOUT THE ASK DEGRADES TO A SEND. ErrTimeout comes back with the sent
// question's id, the question stays in the peer's inbox, and a late reply lands
// in this session's inbox still carrying the original correlation id — so the
// answer is recoverable rather than lost.
func (r *Registry) Ask(ctx context.Context, from, to, text string) (Message, string, error) {
	if from == "" || to == "" {
		return Message{}, "", ErrBadRequest
	}
	if from == to {
		return Message{}, "", ErrCycle // waiting on yourself is the smallest cycle
	}
	if err := validateText(text); err != nil {
		return Message{}, "", err
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return Message{}, "", ErrShutdown
	}
	fromS, ok := r.sessions[from]
	if !ok {
		r.mu.Unlock()
		return Message{}, "", ErrUnknownSender
	}
	toS, ok := r.sessions[to]
	if !ok {
		r.mu.Unlock()
		return Message{}, "", ErrNoPeer
	}
	// Refuse before blocking, never after.
	if r.closesCycle(from, to) {
		r.mu.Unlock()
		return Message{}, "", ErrCycle
	}
	q, err := r.deliver(fromS, toS, deliverSpec{text: text, correlateSelf: true})
	if err != nil {
		r.mu.Unlock()
		return Message{}, "", err
	}
	// Publish the wait-for edge so a peer asking back closes a cycle we can see.
	r.setWaiting(fromS, to, 0)
	r.mu.Unlock()

	r.notify(to, q)

	// sync.Cond has no context-aware Wait; this goroutine turns ctx expiry into
	// a broadcast so the wait loop below re-checks and gives up.
	stop := make(chan struct{})
	defer close(stop)
	go func() {
		select {
		case <-ctx.Done():
			r.mu.Lock()
			r.cond.Broadcast()
			r.mu.Unlock()
		case <-stop:
		}
	}()

	r.mu.Lock()
	defer r.mu.Unlock()
	for {
		// Re-read every pass: the entry can be dropped while this waits.
		s, ok := r.sessions[from]
		if !ok {
			return Message{}, q.ID, ErrUnknownSender
		}
		for i, m := range s.inbox {
			if !m.IsReply || m.CorrelationID != q.ID {
				continue
			}
			// Consume it: the Ask is the delivery, so it must not also be
			// drained later by Take.
			s.inbox = append(s.inbox[:i], s.inbox[i+1:]...)
			clearWaiting(s)
			if !s.live() {
				r.dropFromChannelsLocked(from)
				delete(r.sessions, from)
			}
			r.cond.Broadcast()
			return m, q.ID, nil
		}
		// Shutdown resolves the waiter rather than leaving it on an edge that
		// will never be answered — see Close.
		if r.closed {
			clearWaiting(s)
			r.cond.Broadcast()
			return Message{}, q.ID, ErrShutdown
		}
		if ctx.Err() != nil {
			clearWaiting(s)
			r.cond.Broadcast()
			return Message{}, q.ID, ErrTimeout
		}
		r.cond.Wait()
	}
}
