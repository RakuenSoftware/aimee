package delegates

import (
	"encoding/binary"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func encodeLivenessRequest(content string) []byte {
	req := make([]byte, livenessHeaderLen+len(content))
	binary.LittleEndian.PutUint32(req[0:4], livenessRequestMagic)
	req[4] = wireVersion
	copy(req[livenessHeaderLen:], content)
	return req
}

func TestHandleLivenessRoundtrip(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StageLiveness}

	cases := []struct {
		name      string
		content   string
		wantFlags uint32
	}{
		{"empty", "   \n", LivenessFlagEmpty | LivenessFlagDegenerate},
		{"degenerate", "<tool_call>{\"name\":\"x\"}</tool_call>", LivenessFlagDegenerate},
		{"unexecuted_plan", "I'll inspect the build.\n```\nmake test\n```\n", LivenessFlagUnexecutedPlan | LivenessFlagPrematureStop},
		{"premature_stop", "Done part 1. Would you like me to continue?", LivenessFlagPrematureStop},
		{"clean", "Updated widget.c and verified all unit tests pass.", 0},
	}

	for _, tc := range cases {
		resp, status := Handle(inv, encodeLivenessRequest(tc.content))
		if status != ring.ModuleStatusOK {
			t.Fatalf("%s: status=%v, want OK", tc.name, status)
		}
		if len(resp) != livenessResponseLen || binary.LittleEndian.Uint32(resp[0:4]) != livenessResponseMagic {
			t.Fatalf("%s: malformed response %x", tc.name, resp)
		}
		got := binary.LittleEndian.Uint32(resp[4:8])
		if got != tc.wantFlags {
			t.Errorf("%s: flags=%#x, want %#x", tc.name, got, tc.wantFlags)
		}
	}
}

func TestHandleLivenessRejectsInvalidAndCancelled(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StageLiveness}

	if _, status := Handle(inv, []byte("short")); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("short request: got %v, want InvalidRequest", status)
	}
	badMagic := encodeLivenessRequest("ok")
	badMagic[0] ^= 0xff
	if _, status := Handle(inv, badMagic); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad magic: got %v, want InvalidRequest", status)
	}
	badVersion := encodeLivenessRequest("ok")
	badVersion[4] = 99
	if _, status := Handle(inv, badVersion); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version: got %v, want InvalidRequest", status)
	}
	badReserved := encodeLivenessRequest("ok")
	badReserved[6] = 1
	if _, status := Handle(inv, badReserved); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("nonzero reserved: got %v, want InvalidRequest", status)
	}

	cancelled := ring.ModuleInvocation{StageID: StageLiveness, DeadlineNS: 1}
	if _, status := Handle(cancelled, encodeLivenessRequest("ok")); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled: got %v, want Cancelled", status)
	}
}
