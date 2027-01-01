package benchmarks

import (
	"testing"

	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func encodeAblationRequest(name string) []byte {
	w := modulewire.NewWriter(ablationRequestLen)
	w.U32(ablationRequestMagic)
	w.U32(wireVersion)
	w.U32(uint32(len(name)))
	w.FixedBytes([]byte(name), ablationMaxNameLen)
	return w.Buf
}

func TestResolveAblationPreset(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name string
		mask uint32
		ok   bool
	}{
		{"", ablationAllBits, true},
		{"full", ablationAllBits, true},
		{"no_rescue", ablationAllBits &^ AblationBitRescue, true},
		{"no_respond", ablationAllBits &^ AblationBitRespond, true},
		{"no_sampling", ablationAllBits &^ AblationBitSampling, true},
		{"no_normalize", ablationAllBits &^ AblationBitNormalize, true},
		{"no_retry", ablationAllBits &^ AblationBitRetry, true},
		{"bare", AblationBitConfigured, true},
		{"unknown", 0, false},
	}
	for _, tc := range cases {
		got, ok := ResolveAblationPreset(tc.name)
		if ok != tc.ok || got != tc.mask {
			t.Fatalf("ResolveAblationPreset(%q) = (%#x, %v), want (%#x, %v)", tc.name, got, ok, tc.mask, tc.ok)
		}
	}
}

func TestHandleAblationStage(t *testing.T) {
	t.Parallel()

	reply, status := Handle(ring.ModuleInvocation{StageID: StageAblation}, encodeAblationRequest("no_retry"))
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %v, want OK", status)
	}
	r := modulewire.NewReader(reply, 0)
	if r.U32() != ablationResponseMagic || r.U32() != wireVersion || r.U32() != 0 {
		t.Fatalf("unexpected header in reply")
	}
	if got := r.U32(); got != ablationAllBits&^AblationBitRetry {
		t.Fatalf("mask = %#x, want %#x", got, ablationAllBits&^AblationBitRetry)
	}

	reply, status = Handle(ring.ModuleInvocation{StageID: StageAblation}, encodeAblationRequest("bogus"))
	if status != ring.ModuleStatusOK {
		t.Fatalf("unknown preset status = %v, want OK", status)
	}
	r = modulewire.NewReader(reply, 0)
	if r.U32() != ablationResponseMagic || r.U32() != wireVersion || r.U32() != 1 || r.U32() != 0 {
		t.Fatalf("unexpected unknown-preset reply")
	}

	bad := encodeAblationRequest("full")
	bad[43] = 1 // non-zero trailing padding
	if _, st := Handle(ring.ModuleInvocation{StageID: StageAblation}, bad); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad padding status = %v, want InvalidRequest", st)
	}
}
