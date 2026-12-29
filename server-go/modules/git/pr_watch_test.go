package git

import (
	"encoding/json"
	"strings"
	"testing"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestPRWatchLifecycleAutoMergeAndWakeup(t *testing.T) {
	mgr := NewPRWatchManager()
	now := time.Unix(1700000000, 0)
	mgr.nowFn = func() time.Time { return now }

	reg := mgr.Register(PRWatchRequest{
		Op:              "register",
		Owner:           "RakuenSoftware",
		Repo:            "aimee",
		Number:          3408,
		SessionID:       "ses_123",
		Principal:       "uid:virant",
		AutoMerge:       true,
		MergeMethod:     "squash",
		PollIntervalSec: 20,
		TimeoutSec:      600,
	})
	if !reg.OK || reg.Watch == nil || reg.Watch.State != PRWatchWatching || reg.ActiveCount != 1 {
		t.Fatalf("register: got %+v", reg)
	}
	id := reg.Watch.ID

	// Due returns the newly registered watch immediately.
	due := mgr.Due()
	if !due.OK || len(due.Watches) != 1 || due.Watches[0].ID != id {
		t.Fatalf("due 1: got %+v", due)
	}

	// Pending CI keeps watching and schedules next poll.
	repPending := mgr.Report(PRWatchRequest{Op: "report", WatchID: id, CIVerdict: CIPending})
	if !repPending.OK || repPending.Action != "poll_later" || repPending.WakeAgent || repPending.Watch.State != PRWatchWatching {
		t.Fatalf("pending report: got %+v", repPending)
	}

	// Green CI with auto_merge=true instructs server to execute verified merge.
	repGreen := mgr.Report(PRWatchRequest{Op: "report", WatchID: id, CIVerdict: CISuccess})
	if !repGreen.OK || repGreen.Action != "merge" || repGreen.WakeAgent || repGreen.Watch.State != PRWatchWatching {
		t.Fatalf("green report: got %+v", repGreen)
	}

	// Retryable merge race stays watching.
	repRetry := mgr.Report(PRWatchRequest{Op: "report", WatchID: id, MergeRetryable: true, MergeError: "base branch moved"})
	if !repRetry.OK || repRetry.Action != "poll_later" || repRetry.WakeAgent {
		t.Fatalf("retryable merge: got %+v", repRetry)
	}

	// Successful merge transitions to terminal merged + wakes agent.
	repMerged := mgr.Report(PRWatchRequest{Op: "report", WatchID: id, Merged: true, MergeSHA: "deadbeef1234"})
	if !repMerged.OK || repMerged.Action != "done" || !repMerged.WakeAgent || repMerged.Watch.State != PRWatchMerged || repMerged.Watch.MergeSHA != "deadbeef1234" {
		t.Fatalf("merged report: got %+v", repMerged)
	}
	if repMerged.ActiveCount != 0 {
		t.Fatalf("expected ActiveCount=0 after merge, got %d", repMerged.ActiveCount)
	}
}

func TestPRWatchFailureTimeoutAndChannelWake(t *testing.T) {
	mgr := NewPRWatchManager()
	now := time.Unix(1700000000, 0)
	mgr.nowFn = func() time.Time { return now }

	// 1. Concurrent wait unblocks immediately when CI fails.
	reg := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3409, AutoMerge: true,
	})
	waitCh := make(chan PRWatchResponse, 1)
	go func() {
		waitCh <- mgr.Wait(PRWatchRequest{Op: "wait", WatchID: reg.Watch.ID, WaitMS: 5000}, nil)
	}()
	time.Sleep(30 * time.Millisecond)
	repFail := mgr.Report(PRWatchRequest{
		Op:             "report",
		WatchID:        reg.Watch.ID,
		CIVerdict:      CIFailure,
		FailureSummary: "lint failed: docs-check",
	})
	if !repFail.WakeAgent || repFail.Watch.State != PRWatchFailed {
		t.Fatalf("fail report: got %+v", repFail)
	}
	select {
	case w := <-waitCh:
		if !w.OK || w.TimedOut || w.Watch.State != PRWatchFailed || !strings.Contains(w.Watch.Summary, "docs-check") {
			t.Fatalf("wait wakeup: got %+v", w)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("wait did not unblock on failure")
	}

	// 2. Non-auto_merge transitions to ready on green CI.
	reg2 := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3410, AutoMerge: false,
	})
	repReady := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg2.Watch.ID, CIVerdict: CISuccess})
	if !repReady.WakeAgent || repReady.Watch.State != PRWatchReady {
		t.Fatalf("ready report: got %+v", repReady)
	}

	// 3. Consecutive API errors terminate after threshold.
	reg3 := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3411, AutoMerge: true,
	})
	for i := 1; i < prWatchMaxErrors; i++ {
		r := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg3.Watch.ID, CIVerdict: CIError, Error: "502"})
		if r.WakeAgent || r.Watch.State != PRWatchWatching {
			t.Fatalf("error %d terminated early: %+v", i, r)
		}
	}
	rLast := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg3.Watch.ID, CIVerdict: CIError, Error: "502"})
	if !rLast.WakeAgent || rLast.Watch.State != PRWatchFailed {
		t.Fatalf("5th error should fail watch: %+v", rLast)
	}

	// 4. Timeout expires overdue watch in Due().
	reg4 := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3412, TimeoutSec: 60,
	})
	now = now.Add(61 * time.Second)
	due := mgr.Due()
	if len(due.Expired) != 1 || due.Expired[0].ID != reg4.Watch.ID || due.Expired[0].State != PRWatchTimeout {
		t.Fatalf("expected timeout expiry, got %+v", due)
	}

	// 5. Startup grace on CINone right after push waits 1 cycle, then proceeds on poll #2.
	reg5 := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3413, AutoMerge: true, PollIntervalSec: 25,
	})
	repNone1 := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg5.Watch.ID, CIVerdict: CINone})
	if !repNone1.OK || repNone1.Action != "poll_later" || repNone1.WakeAgent || repNone1.Watch.State != PRWatchWatching {
		t.Fatalf("first CINone inside grace should poll_later, got %+v", repNone1)
	}
	now = now.Add(15 * time.Second)
	repNone2 := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg5.Watch.ID, CIVerdict: CINone})
	if !repNone2.OK || repNone2.Action != "merge" {
		t.Fatalf("second CINone should proceed to merge, got %+v", repNone2)
	}

	// 6. Externally closed PR terminates cleanly and wakes agent.
	reg6 := mgr.Register(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 3414, AutoMerge: true,
	})
	repClosed := mgr.Report(PRWatchRequest{Op: "report", WatchID: reg6.Watch.ID, PRClosed: true})
	if !repClosed.OK || !repClosed.WakeAgent || repClosed.Watch.State != PRWatchCancelled {
		t.Fatalf("closed PR should cancel and wake, got %+v", repClosed)
	}
}

func TestHandlePRWatchStageRoundtrip(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StagePRWatch}
	reqBytes, _ := json.Marshal(PRWatchRequest{
		Op: "register", Owner: "RakuenSoftware", Repo: "aimee", Number: 9999, AutoMerge: true,
	})
	raw, status := Handle(inv, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("register status=%v, want OK", status)
	}
	var resp PRWatchResponse
	if err := json.Unmarshal(raw, &resp); err != nil || !resp.OK || resp.Watch == nil {
		t.Fatalf("register decode: err=%v resp=%+v", err, resp)
	}
	cancelBytes, _ := json.Marshal(PRWatchRequest{Op: "cancel", WatchID: resp.Watch.ID})
	rawCancel, status := Handle(inv, cancelBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("cancel status=%v, want OK", status)
	}
	var cancelResp PRWatchResponse
	if err := json.Unmarshal(rawCancel, &cancelResp); err != nil || cancelResp.Watch.State != PRWatchCancelled {
		t.Fatalf("cancel decode: err=%v resp=%+v", err, cancelResp)
	}
	if _, status := Handle(inv, []byte(`{"op":"bogus"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bogus op: got %v, want InvalidRequest", status)
	}
	cancelled := ring.ModuleInvocation{StageID: StagePRWatch, DeadlineNS: 1}
	if _, status := Handle(cancelled, []byte(`{"op":"list"}`)); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled: got %v, want Cancelled", status)
	}
}
