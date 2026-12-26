package workspace

import (
	"encoding/binary"
	"sync"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// The request/response handoff between a turn that needs work done in a tree and
// the client that holds that tree.
//
// The server side submits an op and waits for its result; the client polls for
// the next op, runs it locally, and posts the result back. Both are ordinary
// module calls: the bus runs handlers concurrently and owns cancellation and
// deadlines, so a handler can park on the handoff and the transport decides how
// long that is allowed to last.
//
// One op at a time per tree. A second submitter waits for the current cycle to
// finish rather than interleaving with it, which is what keeps a sequence of git
// commands against one checkout in order.

const (
	StageRunnerIO uint32 = 3

	ioRequestMagic  uint32 = 0x4f495257 /* "WRIO" */
	ioResponseMagic uint32 = 0x52495257 /* "WRIR" */
	ioHeaderLen            = 12
	ioRespHeaderLen        = 12

	// ioMore says another chunk of this result is still coming, so the caller
	// must drain again. One response per request is the protocol, so a stream is
	// pulled rather than pushed.
	ioMore uint32 = 1
	// A payload is a marshalled file/exec op, bounded by what the bus will carry
	// in one message.
	ioPayloadMax = 1 << 20

	IOOpSubmit  byte = 1
	IOOpPoll    byte = 2
	IOOpRespond byte = 3
	// A chunk of a result that is not finished yet. The client knows which of
	// its responses is the last one; the module does not read the payload, so it
	// is told rather than inferring it.
	IOOpRespondPartial byte = 4
	// Pull the next chunk of a submit that is still streaming.
	IOOpDrain byte = 5

	// How often a parked handler re-checks for cancellation. The bus exposes
	// cancellation as a flag to poll rather than a channel to select on, so the
	// wait is chopped into intervals short enough to stay responsive and long
	// enough not to spin.
	ioWaitTick = 20 * time.Millisecond

	// Safety margin before a poll invocation's bus deadline. Returning idle
	// slightly before the C caller's timeout guarantees the poll goroutine has
	// exited before the HTTP client receives have_op:false and sends its next
	// command — preventing an expiring poll from claiming a fresh op whose
	// reply the bus will discard as cancelled (which otherwise stalls take()
	// for ioResponseTimeout).
	ioPollDeadlineMargin = 150 * time.Millisecond
)

// chunk is one piece of a result. A non-final chunk means the caller must drain
// again for the rest.
type chunk struct {
	payload []byte
	final   bool
}

// exchange is one op in flight: the payload going out, and where its result
// comes back. Results arrive as a stream of chunks; an ordinary op is simply a
// stream of one.
type exchange struct {
	payload []byte
	// Buffered so a client posting chunks is never blocked by how fast the
	// submitter drains them. A stalled reader bounds the producer rather than
	// deadlocking it.
	chunks chan chunk
	// Buffered handoff confirmation from poll(): false means the poller was
	// already closing or past its deadline margin and did not claim the op,
	// so submit() must re-offer it rather than waiting in take().
	accepted chan bool
}

type rendezvous struct {
	// Unbuffered on purpose: a submit is not accepted until a poller actually
	// claims it, so an op is never left sitting in a queue nobody is draining.
	reqs chan *exchange

	// Serializes ops per tree so two concurrent submitters never overwrite
	// pending/inflight on the same rendezvous.
	submitMu sync.Mutex

	mu            sync.Mutex
	pending       *exchange // claimed by a poller, awaiting its response
	// The submit whose result is still being drained. Single-in-flight per tree
	// makes this unambiguous: there is only ever one stream to pull from.
	inflight      *exchange
	activePollers int
	closed        bool
	created       time.Time
	lastPoll      time.Time
	done          chan struct{}
}

const ioChunkBuffer = 64

func newRendezvous() *rendezvous {
	return &rendezvous{reqs: make(chan *exchange), created: time.Now(), done: make(chan struct{})}
}

func (r *rendezvous) close() {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return
	}
	r.closed = true
	// Fail the claimed op and any stream still being drained, so their submitters
	// stop waiting on a client that is no longer there.
	if r.pending != nil {
		close(r.pending.chunks)
		r.pending = nil
	}
	if r.inflight != nil && r.inflight != r.pending {
		r.inflight = nil
	}
	close(r.done)
}

// Registration records an authorized tree; only polling proves that a client
// is serving it. Otherwise a submit pins a shared RPC slot for ten minutes.
func (r *rendezvous) markServing() {
	r.mu.Lock()
	r.lastPoll = time.Now()
	r.mu.Unlock()
}

// idleFor is how long since a client last polled, counting an op still in
// flight as activity.
func (r *rendezvous) idleFor() time.Duration {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.pending != nil || r.inflight != nil || r.activePollers > 0 {
		return 0
	}
	if r.lastPoll.IsZero() {
		return time.Since(r.created)
	}
	return time.Since(r.lastPoll)
}

func (r *rendezvous) hasLiveRunner() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return false
	}
	if r.pending != nil || r.inflight != nil || r.activePollers > 0 {
		return true
	}
	return !r.lastPoll.IsZero() && time.Since(r.lastPoll) < time.Minute
}

func (r *rendezvous) isClosed() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.closed
}

// submit hands one op to whichever client is serving this tree and waits for the
// first chunk of its result. `more` says the result is a stream and the caller
// must drain for the rest. Reports ok=false when the invocation is cancelled or
// the client goes away mid-op — never a partial passed off as complete.
func (r *rendezvous) submit(invocation ring.ModuleInvocation, payload []byte) (
	result []byte, more bool, ok bool) {
	r.submitMu.Lock()
	defer r.submitMu.Unlock()

	item := &exchange{
		payload:  payload,
		chunks:   make(chan chunk, ioChunkBuffer),
		accepted: make(chan bool, 1),
	}

	timer := time.NewTimer(ioWaitTick)
	defer timer.Stop()
	for {
		if invocation.Cancelled() || !r.hasLiveRunner() {
			return nil, false, false
		}
		select {
		case r.reqs <- item:
			if <-item.accepted {
				goto claimed
			}
		case <-r.done:
			return nil, false, false
		case <-timer.C:
			timer.Reset(ioWaitTick)
		}
	}

claimed:
	r.mu.Lock()
	r.inflight = item
	r.mu.Unlock()
	return r.take(invocation, item)
}

// drain pulls the next chunk of the submit currently streaming on this tree.
func (r *rendezvous) drain(invocation ring.ModuleInvocation) ([]byte, bool, bool) {
	r.mu.Lock()
	item := r.inflight
	r.mu.Unlock()
	if item == nil {
		return nil, false, false // nothing is streaming: a drain nobody asked for
	}
	return r.take(invocation, item)
}

// How long take() waits for the next response chunk from a runner that claimed
// an op before declaring the op stalled and releasing the slot. Must exceed
// host_exec's 300s max command timeout while staying below the 600s outer RPC
// deadline so long builds/tests finish cleanly without pinning a turn forever.
var ioResponseTimeout = 330 * time.Second

// take waits for one chunk, clearing the in-flight stream once the last arrives
// or when the invocation is cancelled / the runner stalls or closes.
func (r *rendezvous) take(invocation ring.ModuleInvocation, item *exchange) ([]byte, bool, bool) {
	waitStart := time.Now()
	clearInflight := func() {
		r.mu.Lock()
		if r.inflight == item {
			r.inflight = nil
		}
		if r.pending == item {
			r.pending = nil
		}
		r.mu.Unlock()
	}
	timer := time.NewTimer(ioWaitTick)
	defer timer.Stop()
	for {
		if invocation.Cancelled() || r.isClosed() || time.Since(waitStart) > ioResponseTimeout {
			clearInflight()
			return nil, false, false
		}
		select {
		case next, open := <-item.chunks:
			if !open {
				clearInflight()
				return nil, false, false // closed out from under us
			}
			if next.final {
				clearInflight()
			}
			return next.payload, !next.final, true
		case <-r.done:
			clearInflight()
			return nil, false, false
		case <-timer.C:
			timer.Reset(ioWaitTick)
		}
	}
}

// poll blocks for the next op this client should run. ok=false means the wait
// ended without one — the invocation elapsed, or the tree stopped being served.
// An elapsed poll is the ordinary idle case and the client simply polls again;
// it reports cancelled rather than OK-with-nothing because cancellation
// precedence is the bus's convention, not this module's to reinterpret.
func (r *rendezvous) poll(invocation ring.ModuleInvocation) ([]byte, bool) {
	r.mu.Lock()
	r.activePollers++
	r.lastPoll = time.Now()
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		r.activePollers--
		r.lastPoll = time.Now()
		r.mu.Unlock()
	}()
	hasDeadline := invocation.DeadlineNS != 0
	var margin time.Duration
	if hasDeadline {
		initial := invocation.Remaining(24 * time.Hour)
		if initial <= 0 {
			return nil, false
		}
		margin = ioPollDeadlineMargin
		if initial <= 2*margin {
			margin = initial / 4
		}
	}
	pollExpired := func() bool {
		if invocation.Cancelled() {
			return true
		}
		if hasDeadline && invocation.Remaining(margin+time.Millisecond) <= margin {
			return true
		}
		return false
	}
	timer := time.NewTimer(ioWaitTick)
	defer timer.Stop()
	for {
		if r.isClosed() || pollExpired() {
			return nil, false
		}
		wait := ioWaitTick
		if hasDeadline {
			rem := invocation.Remaining(ioWaitTick+margin) - margin
			if rem <= 0 {
				return nil, false
			}
			if rem < wait {
				wait = rem
			}
		}
		if !timer.Stop() {
			select {
			case <-timer.C:
			default:
			}
		}
		timer.Reset(wait)
		select {
		case item := <-r.reqs:
			r.mu.Lock()
			if r.closed || pollExpired() {
				r.mu.Unlock()
				item.accepted <- false
				return nil, false
			}
			r.pending = item
			r.mu.Unlock()
			item.accepted <- true
			return item.payload, true
		case <-r.done:
			return nil, false
		case <-timer.C:
		}
	}
}

// respond hands one chunk of a result back to the waiting submitter. `final`
// releases the claim; a partial keeps it, because the client is still producing.
func (r *rendezvous) respond(payload []byte, final bool) bool {
	r.mu.Lock()
	r.lastPoll = time.Now()
	item := r.pending
	if final {
		r.pending = nil
	}
	closed := r.closed
	r.mu.Unlock()
	if closed || item == nil {
		return false // nothing was claimed: a response nobody asked for
	}
	select {
	case item.chunks <- chunk{payload: payload, final: final}:
		return true
	default:
		// The submitter is not keeping up and the buffer is full. Refuse rather
		// than block the client here: blocking would hold the claim open and
		// stall the tree for every later op.
		return false
	}
}

func ioResponse(payload []byte, more bool) []byte {
	response := make([]byte, ioRespHeaderLen+len(payload))
	binary.LittleEndian.PutUint32(response[0:4], ioResponseMagic)
	if more {
		binary.LittleEndian.PutUint32(response[4:8], ioMore)
	}
	binary.LittleEndian.PutUint32(response[8:12], uint32(len(payload)))
	copy(response[ioRespHeaderLen:], payload)
	return response
}

func handleRunnerIO(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < ioHeaderLen ||
		binary.LittleEndian.Uint32(request[0:4]) != ioRequestMagic || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	op := request[5]
	idLen := int(binary.LittleEndian.Uint16(request[6:8]))
	payloadLen := int(binary.LittleEndian.Uint32(request[8:12]))
	if idLen == 0 || idLen > runnerIDMax || payloadLen > ioPayloadMax ||
		len(request) != ioHeaderLen+idLen+payloadLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	switch op {
	case IOOpSubmit, IOOpPoll, IOOpRespond, IOOpRespondPartial, IOOpDrain:
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	id := string(request[ioHeaderLen : ioHeaderLen+idLen])
	payload := request[ioHeaderLen+idLen:]

	// A channel that has already been closed must not be reopened by a late
	// poll racing shutdown (which would park for the full long-poll window and
	// leak an entry). Return Cancelled for poll/drain so the exiting poller
	// finishes immediately without hitting the unserved pacing sleep.
	if isRunnerChannel(id) && channelWasClosed(id) {
		switch op {
		case IOOpPoll, IOOpDrain, IOOpRespond, IOOpRespondPartial:
			return []byte("runner channel closed"), ring.ModuleStatusCancelled
		case IOOpSubmit:
			return []byte("runner channel closed"), ring.ModuleStatusCapabilityAbsent
		default:
			return []byte("invalid op for closed runner channel"), ring.ModuleStatusInvalidRequest
		}
	}

	point := runnerFor(id)
	if point == nil {
		// Nobody is serving this tree. Say so rather than parking the caller on a
		// rendezvous that will never be drained.
		//
		// CAPABILITY_ABSENT, not INVALID_REQUEST. The request was perfectly well
		// formed; what is missing is a runner. A caller cannot tell a malformed
		// request from an unserved tree if both arrive as INVALID_REQUEST, and
		// that mattered: the poll path treated "unserved" as "nothing pending
		// yet" and re-polled immediately, forever, because the wait that paces
		// the loop only happens once a rendezvous exists. Naming the condition
		// is what lets the caller stop, back off, or say so.
		return nil, ring.ModuleStatusCapabilityAbsent
	}

	switch op {
	case IOOpSubmit:
		if !point.hasLiveRunner() {
			return nil, ring.ModuleStatusCapabilityAbsent
		}
		result, more, ok := point.submit(invocation, payload)
		if !ok {
			return nil, ring.ModuleStatusCancelled
		}
		return ioResponse(result, more), ring.ModuleStatusOK
	case IOOpDrain:
		next, more, ok := point.drain(invocation)
		if !ok {
			return nil, ring.ModuleStatusCancelled
		}
		return ioResponse(next, more), ring.ModuleStatusOK
	case IOOpPoll:
		next, ok := point.poll(invocation)
		if !ok {
			return nil, ring.ModuleStatusCancelled
		}
		return ioResponse(next, false), ring.ModuleStatusOK
	default: // IOOpRespond / IOOpRespondPartial
		if !point.respond(payload, op == IOOpRespond) {
			return []byte("no pending op for respond"), ring.ModuleStatusInvalidRequest
		}
		return ioResponse(nil, false), ring.ModuleStatusOK
	}
}
