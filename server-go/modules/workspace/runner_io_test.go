package workspace

import (
	"encoding/binary"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"golang.org/x/sys/unix"
)

func ioRequest(op byte, id string, payload []byte) []byte {
	request := make([]byte, ioHeaderLen+len(id)+len(payload))
	binary.LittleEndian.PutUint32(request[0:4], ioRequestMagic)
	request[4] = wireVersion
	request[5] = op
	binary.LittleEndian.PutUint16(request[6:8], uint16(len(id)))
	binary.LittleEndian.PutUint32(request[8:12], uint32(len(payload)))
	copy(request[ioHeaderLen:], id)
	copy(request[ioHeaderLen+len(id):], payload)
	return request
}

func io(op byte, id string, payload []byte) ([]byte, ring.ModuleStatus) {
	body, _, status := ioFull(op, id, payload)
	return body, status
}

// ioFull also reports whether more chunks of this result are still coming.
func ioFull(op byte, id string, payload []byte) ([]byte, bool, ring.ModuleStatus) {
	response, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO},
		ioRequest(op, id, payload))
	if status != ring.ModuleStatusOK {
		return nil, false, status
	}
	more := binary.LittleEndian.Uint32(response[4:8])&ioMore != 0
	length := int(binary.LittleEndian.Uint32(response[8:12]))
	return response[ioRespHeaderLen : ioRespHeaderLen+length], more, status
}

// The whole point of the rendezvous: work the server needs done reaches the
// client holding the tree, and its result comes back to the caller that asked.
func TestRunnerIOCarriesAnOpToTheClientAndItsResultBack(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	var wg sync.WaitGroup
	wg.Add(1)
	var got []byte
	var status ring.ModuleStatus
	go func() {
		defer wg.Done()
		got, status = io(IOOpSubmit, "/srv/repo", []byte("rev-parse"))
	}()

	// The client side: claim the op, run it, post the result.
	var claimed []byte
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		next, pollStatus := io(IOOpPoll, "/srv/repo", nil)
		if pollStatus == ring.ModuleStatusOK && len(next) > 0 {
			claimed = next
			break
		}
	}
	if string(claimed) != "rev-parse" {
		t.Fatalf("client claimed %q, want the submitted op", claimed)
	}
	if _, respondStatus := io(IOOpRespond, "/srv/repo", []byte("/srv/repo")); respondStatus != ring.ModuleStatusOK {
		t.Fatalf("respond status = %d", respondStatus)
	}

	wg.Wait()
	if status != ring.ModuleStatusOK || string(got) != "/srv/repo" {
		t.Fatalf("submitter got %q status %d", got, status)
	}
}

// A tree nobody is serving must fail fast. Parking the caller on a rendezvous
// that will never be drained would wedge the turn instead of failing it.
//
// It must fail as CAPABILITY_ABSENT, NOT as INVALID_REQUEST. The distinction is
// load-bearing: the request is well formed, and a caller that cannot tell "you
// sent nonsense" from "nobody is serving this tree" treats the second as
// "nothing pending yet" and re-polls immediately. That is a permanent condition
// driving an unbounded retry loop — observed on a live appliance as 664,408
// identical log lines in 25 minutes, ~440/second, drowning every other line.
func TestRunnerIORefusesATreeNobodyIsServing(t *testing.T) {
	reset()
	if _, status := io(IOOpSubmit, "/srv/unserved", []byte("op")); status != ring.ModuleStatusCapabilityAbsent {
		t.Fatalf("submit to an unserved tree status = %d, want CapabilityAbsent", status)
	}
	if _, status := io(IOOpPoll, "/srv/unserved", nil); status != ring.ModuleStatusCapabilityAbsent {
		t.Fatalf("poll on an unserved tree status = %d, want CapabilityAbsent", status)
	}
	// A genuinely malformed request must still be INVALID_REQUEST, or the new
	// signal is useless — both cases would collapse again, the other way.
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO},
		[]byte("not a runner-io frame")); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("malformed frame status = %d, want InvalidRequest", status)
	}
}

// When the client goes away mid-op its submitter has to be released, not left
// waiting on a result that is never coming.
func TestRunnerIOReleasesASubmitterWhenTheClientLeaves(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	done := make(chan ring.ModuleStatus, 1)
	go func() {
		_, status := io(IOOpSubmit, "/srv/repo", []byte("op"))
		done <- status
	}()

	// Let the submitter park on the handoff, then pull the client out.
	time.Sleep(50 * time.Millisecond)
	call(t, RunnerOpUnregister, "/srv/repo")

	select {
	case status := <-done:
		if status == ring.ModuleStatusOK {
			t.Fatalf("submitter reported OK after its client left")
		}
	case <-time.After(2 * time.Second):
		t.Fatal("submitter never returned after its client left")
	}
}

// A poll that elapses with nothing pending is the ordinary idle case; the client
// just polls again. It reports cancelled rather than OK-with-nothing because
// cancellation precedence belongs to the bus, and a module reinterpreting it
// would make an elapsed poll indistinguishable from a real answer of "no work".
func TestRunnerIOElapsedPollReportsCancelledSoTheClientRepolls(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	// DeadlineNS 1 is already past, so the wait ends immediately.
	_, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO, DeadlineNS: 1},
		ioRequest(IOOpPoll, "/srv/repo", nil))
	if status != ring.ModuleStatusCancelled {
		t.Fatalf("elapsed poll status = %d, want cancelled", status)
	}
}

// A result that arrives in pieces. One response per request is the protocol, so
// the submitter is told there is more and pulls the rest; the alternative is
// buffering a whole LLM response before anyone sees a token of it.
func TestRunnerIOStreamsAResultInChunks(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	type outcome struct {
		chunks []string
		ok     bool
	}
	got := make(chan outcome, 1)
	go func() {
		var chunks []string
		body, more, status := ioFull(IOOpSubmit, "/srv/repo", []byte("run agent"))
		if status != ring.ModuleStatusOK {
			got <- outcome{nil, false}
			return
		}
		chunks = append(chunks, string(body))
		for more {
			body, more, status = ioFull(IOOpDrain, "/srv/repo", nil)
			if status != ring.ModuleStatusOK {
				got <- outcome{nil, false}
				return
			}
			chunks = append(chunks, string(body))
		}
		got <- outcome{chunks, true}
	}()

	// Client side: claim the op, then emit two partials and a final.
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if next, status := io(IOOpPoll, "/srv/repo", nil); status == ring.ModuleStatusOK && len(next) > 0 {
			break
		}
	}
	for _, part := range []string{"tok1", "tok2"} {
		if _, status := io(IOOpRespondPartial, "/srv/repo", []byte(part)); status != ring.ModuleStatusOK {
			t.Fatalf("partial %q status = %d", part, status)
		}
	}
	if _, status := io(IOOpRespond, "/srv/repo", []byte("done")); status != ring.ModuleStatusOK {
		t.Fatalf("final status = %d", status)
	}

	select {
	case result := <-got:
		if !result.ok {
			t.Fatal("submitter failed mid-stream")
		}
		want := []string{"tok1", "tok2", "done"}
		if len(result.chunks) != len(want) {
			t.Fatalf("chunks = %v, want %v", result.chunks, want)
		}
		for i := range want {
			if result.chunks[i] != want[i] {
				t.Fatalf("chunks = %v, want %v", result.chunks, want)
			}
		}
	case <-time.After(5 * time.Second):
		t.Fatal("submitter never finished draining")
	}

	// The stream is over, so there is nothing left to pull.
	if _, _, status := ioFull(IOOpDrain, "/srv/repo", nil); status == ring.ModuleStatusOK {
		t.Fatal("drain after the final chunk succeeded")
	}
}

// A partial keeps the claim: the client is still producing, so the tree is not
// free for the next op yet.
func TestRunnerIOPartialKeepsTheClaimAndFinalReleasesIt(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	submitDone := make(chan struct{})
	go func() {
		defer close(submitDone)
		_, _, _ = ioFull(IOOpSubmit, "/srv/repo", []byte("op"))
	}()

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if next, status := io(IOOpPoll, "/srv/repo", nil); status == ring.ModuleStatusOK && len(next) > 0 {
			break
		}
	}
	if _, status := io(IOOpRespondPartial, "/srv/repo", []byte("a")); status != ring.ModuleStatusOK {
		t.Fatalf("first partial status = %d", status)
	}
	// Still claimed, so a second partial is accepted.
	if _, status := io(IOOpRespondPartial, "/srv/repo", []byte("b")); status != ring.ModuleStatusOK {
		t.Fatalf("second partial status = %d", status)
	}
	if _, status := io(IOOpRespond, "/srv/repo", []byte("z")); status != ring.ModuleStatusOK {
		t.Fatalf("final status = %d", status)
	}
	<-submitDone
	// Released: a further response belongs to no claim.
	if _, status := io(IOOpRespond, "/srv/repo", []byte("extra")); status == ring.ModuleStatusOK {
		t.Fatal("a response after the final one was accepted")
	}
}

// A response nobody is waiting for is a protocol error, not something to file
// against whatever op happens to come next.
func TestRunnerIORejectsAnUnclaimedResponse(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled
	if _, status := io(IOOpRespond, "/srv/repo", []byte("result")); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("unclaimed respond status = %d", status)
	}
}

func TestRunnerIORejectsInvalidEnvelope(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing() // model a client that has already polled

	short := ioRequest(IOOpPoll, "/srv/repo", nil)[:ioHeaderLen-1]
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO}, short); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("truncated-header status = %d", status)
	}

	// A length field that disagrees with the body it describes.
	lying := ioRequest(IOOpPoll, "/srv/repo", nil)
	binary.LittleEndian.PutUint32(lying[8:12], 64)
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO}, lying); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("payload-length-mismatch status = %d", status)
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO},
		ioRequest(9, "/srv/repo", nil)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("unknown-op status = %d", status)
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO},
		ioRequest(IOOpPoll, strings.Repeat("a", runnerIDMax+1), nil)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("oversized-id status = %d", status)
	}
}

func TestRegisteredWorkspaceWithoutPollerFailsPromptly(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/offline")
	started := time.Now()
	if _, status := io(IOOpSubmit, "/srv/offline", []byte("rev-parse")); status != ring.ModuleStatusCapabilityAbsent {
		t.Fatalf("offline runner status: %v", status)
	}
	if time.Since(started) > time.Second {
		t.Fatal("offline runner occupied the RPC pool")
	}
	point := runnerFor("/srv/offline")
	point.lastPoll = time.Now().Add(-2 * time.Minute)
	if _, status := io(IOOpSubmit, "/srv/offline", []byte("rev-parse")); status != ring.ModuleStatusCapabilityAbsent {
		t.Fatalf("stale runner status: %v", status)
	}
}

const (
	channelA = "runner:0123456789abcdef0123456789abcdef"
	channelB = "runner:fedcba9876543210fedcba9876543210"
)

// An op sent on a client's channel is run by that client: not by another
// client's channel, and not by a runner serving the tree itself. Before
// channels every aimee command in the tree polled the tree's own id, so a push
// could be claimed and run by another session's process, with its credentials.
func TestRunnerChannelOpsReachOnlyTheirOwnClient(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/repo")
	runnerFor("/srv/repo").markServing()
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpRegister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("register channel A: %d", status)
	}
	runnerFor(channelB) // another client's first poll opens its channel

	var wg sync.WaitGroup
	wg.Add(1)
	var got []byte
	go func() {
		defer wg.Done()
		got, _ = io(IOOpSubmit, channelA, []byte("push"))
	}()

	// Neither the tree's runner nor another channel is handed the op, though it
	// is waiting to be claimed while they poll.
	time.Sleep(100 * time.Millisecond)
	for _, other := range []string{"/srv/repo", channelB} {
		var now unix.Timespec
		if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &now); err != nil {
			t.Fatal(err)
		}
		deadline := uint64(now.Nano()) + uint64(200*time.Millisecond)
		response, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO, DeadlineNS: deadline},
			ioRequest(IOOpPoll, other, nil))
		if status == ring.ModuleStatusOK {
			t.Fatalf("%s claimed %q, an op sent on channel A", other, response)
		}
	}
	var claimed []byte
	for deadline := time.Now().Add(2 * time.Second); time.Now().Before(deadline); {
		if next, status := io(IOOpPoll, channelA, nil); status == ring.ModuleStatusOK && len(next) > 0 {
			claimed = next
			break
		}
	}
	if string(claimed) != "push" {
		t.Fatalf("channel A claimed %q", claimed)
	}
	if _, status := io(IOOpRespond, channelA, []byte("pushed")); status != ring.ModuleStatusOK {
		t.Fatalf("respond: %d", status)
	}
	wg.Wait()
	if string(got) != "pushed" {
		t.Fatalf("submitter got %q", got)
	}
}

// A channel is a client's own: only its id names it, it never serves a path,
// and closing it fails anything still waiting rather than stranding it.
func TestRunnerChannelIsPrivateAndCloses(t *testing.T) {
	reset()
	for _, bad := range []string{"runner:", "runner:XYZ", "runner:0123456789ABCDEF0123456789ABCDEF"} {
		if isRunnerChannel(bad) {
			t.Fatalf("%q accepted as a channel", bad)
		}
	}
	runnerFor(channelA)
	if id := serverFor("/srv/repo/file"); id != "" {
		t.Fatalf("a channel served a path: %q", id)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpUnregister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("close channel: %d", status)
	}
	runnersMu.Lock()
	_, open := channels[channelA]
	runnersMu.Unlock()
	if open {
		t.Fatal("closed channel still open")
	}
}

// A runner that claims an op and then stalls without responding must time out
// at ioResponseTimeout and clear pending/inflight rather than pinning the tree
// for the 600s outer RPC deadline.
func TestRunnerIOTimeoutClearsStalledInflightOp(t *testing.T) {
	reset()
	prev := ioResponseTimeout
	ioResponseTimeout = 80 * time.Millisecond
	defer func() { ioResponseTimeout = prev }()

	call(t, RunnerOpRegister, "/srv/stalled")
	r := runnerFor("/srv/stalled")
	r.markServing()

	var wg sync.WaitGroup
	wg.Add(1)
	var status ring.ModuleStatus
	go func() {
		defer wg.Done()
		_, status = io(IOOpSubmit, "/srv/stalled", []byte("git-pr"))
	}()

	// Claim the op, then drop without calling IOOpRespond.
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		next, pollStatus := io(IOOpPoll, "/srv/stalled", nil)
		if pollStatus == ring.ModuleStatusOK && len(next) > 0 {
			break
		}
	}

	wg.Wait()
	if status != ring.ModuleStatusCancelled {
		t.Fatalf("stalled submit status = %d, want Cancelled", status)
	}
	r.mu.Lock()
	leaked := r.inflight != nil || r.pending != nil
	r.mu.Unlock()
	if leaked {
		t.Fatal("timed-out op left pending/inflight set on rendezvous")
	}
}

// An idle poll with a bus deadline must exit before the caller's deadline by
// ioPollDeadlineMargin so the poll goroutine is gone before the client receives
// have_op:false and dispatches its next command.
func TestRunnerPollExitsBeforeDeadlineMargin(t *testing.T) {
	reset()
	runnerFor(channelA)

	var now unix.Timespec
	if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &now); err != nil {
		t.Fatal(err)
	}
	budget := 500 * time.Millisecond
	deadline := uint64(now.Nano()) + uint64(budget)
	start := time.Now()
	_, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO, DeadlineNS: deadline},
		ioRequest(IOOpPoll, channelA, nil))
	elapsed := time.Since(start)
	if status != ring.ModuleStatusCancelled {
		t.Fatalf("idle poll status = %d, want Cancelled", status)
	}
	// Must finish at least ~100ms before the 500ms bus deadline (margin is 150ms).
	if elapsed > budget-100*time.Millisecond {
		t.Fatalf("idle poll took %v for %v deadline (did not honor safety margin)", elapsed, budget)
	}
}

// A runner actively executing a long command (>1m) is still live while pending
// or inflight is set, even though it cannot issue a new poll until done.
func TestRunnerHasLiveRunnerWhileOpInflight(t *testing.T) {
	reset()
	call(t, RunnerOpRegister, "/srv/long-build")
	r := runnerFor("/srv/long-build")
	r.mu.Lock()
	r.lastPoll = time.Now().Add(-2 * time.Minute)
	r.pending = &exchange{payload: []byte("build")}
	r.mu.Unlock()
	if !r.hasLiveRunner() {
		t.Fatal("hasLiveRunner() = false while an op is actively pending")
	}
	r.mu.Lock()
	r.pending = nil
	r.mu.Unlock()
	if r.hasLiveRunner() {
		t.Fatal("hasLiveRunner() = true with stale lastPoll and no active op")
	}
	if ioResponseTimeout < 300*time.Second {
		t.Fatalf("ioResponseTimeout = %v, must cover host_exec 300s max timeout", ioResponseTimeout)
	}
}

// Closing a private runner channel must wake any blocked poll immediately so
// short-lived CLI/MCP commands do not wait out the full 20s long-poll window.
func TestRunnerChannelCloseWakesBlockedPollImmediately(t *testing.T) {
	reset()
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpRegister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("register channel: %d", status)
	}

	var now unix.Timespec
	if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &now); err != nil {
		t.Fatal(err)
	}
	deadline := uint64(now.Nano()) + uint64(10*time.Second)

	done := make(chan ring.ModuleStatus, 1)
	start := time.Now()
	go func() {
		_, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO, DeadlineNS: deadline},
			ioRequest(IOOpPoll, channelA, nil))
		done <- status
	}()

	time.Sleep(40 * time.Millisecond)
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpUnregister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("close channel: %d", status)
	}

	select {
	case status := <-done:
		if status != ring.ModuleStatusCancelled {
			t.Fatalf("woken poll status = %d, want Cancelled", status)
		}
		if elapsed := time.Since(start); elapsed > time.Second {
			t.Fatalf("closed channel poll took %v to wake", elapsed)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("blocked poll did not wake after channel close")
	}
}

// A late poll that arrives after close must not recreate the closed channel or
// park for the long-poll window.
func TestRunnerChannelClosePreventsLatePollReopen(t *testing.T) {
	reset()
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpRegister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("register channel: %d", status)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StageRunner},
		runnerRequest(RunnerOpUnregister, channelA)); status != ring.ModuleStatusOK {
		t.Fatalf("close channel: %d", status)
	}

	var now unix.Timespec
	if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &now); err != nil {
		t.Fatal(err)
	}
	deadline := uint64(now.Nano()) + uint64(10*time.Second)
	start := time.Now()
	_, status := Handle(ring.ModuleInvocation{StageID: StageRunnerIO, DeadlineNS: deadline},
		ioRequest(IOOpPoll, channelA, nil))
	if status != ring.ModuleStatusCancelled {
		t.Fatalf("late poll on closed channel status = %d, want Cancelled", status)
	}
	if elapsed := time.Since(start); elapsed > time.Second {
		t.Fatalf("late poll on closed channel took %v", elapsed)
	}
	runnersMu.Lock()
	_, reopened := channels[channelA]
	runnersMu.Unlock()
	if reopened {
		t.Fatal("late poll reopened a closed channel")
	}
}
