package peerwire

import (
	"errors"

	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/peer"
)

// Status is the DOMAIN outcome of a well-formed call, carried in the response
// frame's status word.
//
// There are THREE outcome levels here, not two, and keeping them apart is what
// makes the governance tap readable:
//
//	ModuleStatus non-OK       I could not understand the question
//	                          (undecodable frame, unknown stage, cancellation)
//	fields-v2 status non-OK   I understood, and I REFUSE
//	                          (hop_limit, cycle, denied, inbox_full, no_peer)
//	StatusOK + outcome value  I understood, and the ANSWER is no
//	                          (grant_exists -> "0", an empty inbox -> no rows)
//
// The middle and bottom rows are the easy ones to conflate, and conflating them
// costs exactly what the split was built to prevent: a tap that sees a steady
// rate of non-OK cannot tell "policy is working as designed" from "something is
// wrong". So a question whose truthful answer is "no" — does this grant exist,
// is there mail — answers StatusOK and puts the no in a field. A request that
// did not happen and needs the caller to do something differently is a refusal.
//
// The line between them is whether the caller must change what it does.
// `denied` on a SEND is a refusal: the message did not go and the caller needs
// a grant. `grant_exists` returning false is an answer: nothing failed, and it
// is also the audit event that records someone asking.
//
// One case sits on the line and is deliberately a refusal: reading the inbox of
// a session that does not exist. "No such session" and "no mail" are
// indistinguishable as a count, and answering StatusOK with zero rows is how a
// caller polling for a reply waits forever on a session that was torn down.
//
// This matches db1, which draws the same three-way line: its family handler
// returns a domain status alongside ring.ModuleStatusOK, and carries outcomes
// like a jti replay as a VALUE at StatusOK rather than as a refusal.
type Status uint32

const (
	// Values are EXPLICIT, not iota. This integer is what crosses the wire, so
	// inserting a status in the middle would silently renumber every one after it
	// and a peer built against either side would misread the rest. New statuses
	// APPEND, exactly as message cells do; the numbers are a contract, not an
	// ordering convenience.
	StatusOK            Status = 0
	StatusNoPeer        Status = 1
	StatusDenied        Status = 2
	StatusInboxFull     Status = 3
	StatusHopLimit      Status = 4
	StatusCycle         Status = 5
	StatusTimeout       Status = 6
	StatusSelf          Status = 7
	StatusTooLong       Status = 8
	StatusLabelTaken    Status = 9
	StatusUnknownSender Status = 10
	StatusBadRequest    Status = 11
	StatusShutdown      Status = 12
	StatusNoChannel     Status = 13
	StatusNotMember     Status = 14
	StatusChannelFull   Status = 15
	// StatusUnavailable is a dependency that did not ANSWER, which is not the
	// same as answering no. A fact about the moment rather than about the
	// request, so a caller retries it unchanged.
	//
	// This comment used to say it was THE ONE status worth retrying, and that
	// was false: inbox_full drains, timeout may be answered next time,
	// channel_full and at_capacity both clear. A caller believing it would keep
	// retrying an unreachable store and give up on an inbox that empties in
	// seconds. See Retryable, which is the answer that comment was pretending to
	// be.
	StatusUnavailable Status = 16
	// StatusUnclassified is an error the module could not name. It is NOT
	// bad_request: telling a caller its request was malformed when the module
	// merely failed in a way it does not classify sends them to fix a call that
	// was fine. One says "change what you sent", the other says "this is a bug
	// worth reporting".
	StatusUnclassified Status = 17
	// StatusAtCapacity is a TABLE at its ceiling, as distinct from a malformed
	// request. Reported as bad_request, a caller goes on correcting arguments
	// that were never wrong; reported as capacity, it waits or stops creating.
	StatusAtCapacity Status = 18
	// StatusNoDirectory is this module having NO session directory wired, so it
	// cannot answer any question about who exists. Distinct from
	// StatusUnavailable, which is the one status a caller should retry on: this
	// one is permanent until the module is rebuilt differently, and a caller
	// retrying against it never stops.
	//
	// It exists because the deployed module was in exactly this state and said
	// unknown_sender instead -- an answer about the CALLER'S session, from a
	// module that had no way to know about any session at all. Every refusal
	// check in the container run passed against it.
	StatusNoDirectory Status = 19
	// StatusDirectoryRefused is the directory understanding a request and
	// REFUSING it: the module asked for something the directory will not accept.
	//
	// Distinct from unavailable, which means retry, and from bad_request, which
	// blames the caller. This one is neither -- the caller's request was fine and
	// the defective one was the module's, so the caller can only report it. It is
	// also not unclassified: that status means an error the module could not
	// NAME, and this one has a name.
	//
	// It exists because a refusal was reaching callers as `unavailable`. The
	// registry wrapped anything that was not absence into "did not answer", so a
	// permanent refusal became the one status that means try again -- a retry
	// loop over a request that can never succeed.
	StatusDirectoryRefused Status = 20

	// StatusCount is one past the highest status, and the pinning test asserts
	// against it.
	//
	// Without it the pinned list is a transcription that does not know a status
	// was added, which is not hypothetical: StatusUnclassified and
	// StatusAtCapacity were both declared, given String() arms, used on the wire,
	// and never pinned -- and every guard stayed green. The compiler catches an
	// insert that duplicates a case; the pinned values catch a renumber into a
	// gap; only this catches an addition that never joined the list. All three are
	// needed, and each is invisible to the others.
	StatusCount = 21
)

// Retryable reports whether a caller should try the SAME request again.
//
// A peer asked which of a module's statuses a caller can actually NAME, and the
// honest answer here was: all of them individually, and none of them as a class.
// Twenty-one constants and a doc comment claiming one was retryable is not a
// classification, it is a promise about one member of a set whose other members
// cannot be named -- and that promise was wrong besides.
//
// The line is the one this module draws everywhere else. A decision about the
// REQUEST is permanent: the same bytes will be refused the same way, and the
// caller must change something or stop. A fact about the MOMENT is not: nothing
// about the request is wrong and the world may differ next time.
//
// Deliberately EXHAUSTIVE rather than defaulting. A status added without landing
// in one of these arms is caught by the test below, because "I do not recognise
// this" must not silently mean either answer -- a caller looping on an
// unrecognised permanent failure never stops, and one giving up on an
// unrecognised transient failure loses work that would have succeeded.
func (s Status) Retryable() bool {
	switch s {
	case StatusInboxFull, // the receiver drains it
		StatusTimeout,     // the peer may answer next time
		StatusChannelFull, // a member may leave
		StatusUnavailable, // the dependency may recover
		StatusAtCapacity,  // the table may free a slot
		StatusShutdown:    // this process is going; its successor is not
		return true
	case StatusOK, // nothing failed, so there is nothing to retry
		StatusNoPeer, StatusDenied, StatusHopLimit, StatusCycle, StatusSelf,
		StatusTooLong, StatusLabelTaken, StatusUnknownSender, StatusBadRequest,
		StatusNoChannel, StatusNotMember, StatusNoDirectory, StatusDirectoryRefused:
		return false
	case StatusUnclassified:
		// An error the module could not name. Not retryable, because a failure
		// nobody classified is not evidence that trying again is safe.
		return false
	default:
		// Unrecognised: refuse to guess. Same reasoning as String() declining to
		// borrow a real status name.
		return false
	}
}

// StatusFor maps a registry error onto its wire status.
func StatusFor(err error) Status {
	switch {
	case err == nil:
		return StatusOK
	case errors.Is(err, peer.ErrNoPeer):
		return StatusNoPeer
	case errors.Is(err, peer.ErrDenied), errors.Is(err, peer.ErrOwnerMismatch):
		// Both are "you are not permitted to act here", which is the fact a
		// caller acts on; the errors stay distinct so a log says which.
		return StatusDenied
	case errors.Is(err, peer.ErrInboxFull):
		return StatusInboxFull
	case errors.Is(err, peer.ErrHopLimit):
		return StatusHopLimit
	case errors.Is(err, peer.ErrCycle):
		return StatusCycle
	case errors.Is(err, peer.ErrTimeout):
		return StatusTimeout
	case errors.Is(err, peer.ErrSelf):
		return StatusSelf
	case errors.Is(err, peer.ErrTooLong):
		return StatusTooLong
	case errors.Is(err, peer.ErrLabelTaken):
		return StatusLabelTaken
	case errors.Is(err, peer.ErrUnknownSender):
		return StatusUnknownSender
	case errors.Is(err, peer.ErrShutdown):
		return StatusShutdown
	case errors.Is(err, peer.ErrNoChannel):
		return StatusNoChannel
	case errors.Is(err, peer.ErrNotMember):
		return StatusNotMember
	case errors.Is(err, peer.ErrChannelFull), errors.Is(err, peer.ErrChannelsFull):
		return StatusChannelFull
	// Ordered before ErrDirectoryUnavailable deliberately: "there is none" must
	// not be answered by the arm that means "it did not reply this time".
	case errors.Is(err, peer.ErrNoDirectory):
		return StatusNoDirectory
	// The directory understood and REFUSED, which is a defect in the request
	// this module built rather than anything the caller sent. Unclassified
	// rather than bad_request for exactly that reason -- bad_request tells the
	// caller to fix a call that was fine -- and never unavailable, which would
	// have them retry something that can never be accepted.
	case errors.Is(err, peer.ErrDirectoryRefused):
		return StatusDirectoryRefused
	case errors.Is(err, peer.ErrDirectoryUnavailable):
		return StatusUnavailable
	case errors.Is(err, peer.ErrRegistryFull), errors.Is(err, peer.ErrGrantsFull):
		return StatusAtCapacity
	case errors.Is(err, peer.ErrBadRequest), errors.Is(err, peer.ErrChannelNameBad):
		return StatusBadRequest
	default:
		return StatusUnclassified
	}
}

// String names a status for logs and the audit stream.
func (s Status) String() string {
	switch s {
	case StatusOK:
		return "ok"
	case StatusNoPeer:
		return "no_peer"
	case StatusDenied:
		return "denied"
	case StatusInboxFull:
		return "inbox_full"
	case StatusHopLimit:
		return "hop_limit"
	case StatusCycle:
		return "cycle"
	case StatusTimeout:
		return "timeout"
	case StatusSelf:
		return "self"
	case StatusTooLong:
		return "too_long"
	case StatusLabelTaken:
		return "label_taken"
	case StatusUnknownSender:
		return "unknown_sender"
	case StatusShutdown:
		return "shutdown"
	case StatusNoChannel:
		return "no_channel"
	case StatusNotMember:
		return "not_member"
	case StatusChannelFull:
		return "channel_full"
	case StatusUnavailable:
		return "unavailable"
	case StatusBadRequest:
		return "bad_request"
	case StatusUnclassified:
		return "unclassified"
	case StatusAtCapacity:
		return "at_capacity"
	case StatusNoDirectory:
		return "no_directory"
	case StatusDirectoryRefused:
		return "directory_refused"
	default:
		// Deliberately NOT the name of a real status. Falling through to
		// "bad_request" made an unrecognised value indistinguishable from one a
		// caller acts on, and it is what let StatusBadRequest live without an
		// arm of its own.
		//
		// This default is also what makes the compile-time guard on these
		// constants work: every status having an arm is what turns an inserted
		// value into a duplicate case the compiler refuses. A status added
		// WITHOUT an arm compiles, lands here, and only the pinning test catches
		// it -- so that arm is load-bearing, not decoration.
		return "unknown_status"
	}
}
