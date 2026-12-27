package server

import (
	"encoding/json"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/identity"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"testing"
)

func TestIdentityAndConflictingRole(t *testing.T) {
	t.Parallel()
	home := t.TempDir()
	original, err := identity.Ensure(home, "server")
	if err != nil {
		t.Fatal(err)
	}
	handler, err := NewHandler(home)
	if err != nil {
		t.Fatal(err)
	}
	raw, status := handler(ring.ModuleInvocation{StageID: StageIdentity}, []byte(`{"operation":"identity"}`))
	var got identity.Identity
	if status != ring.ModuleStatusOK || json.Unmarshal(raw, &got) != nil || got != original {
		t.Fatal("wrong identity")
	}
	for _, request := range []string{`{"operation":"switch","role":"kb"}`, `{"operation":"identity","role":"server"}`, `{"operation":"identity"}{}`} {
		if _, status := handler(ring.ModuleInvocation{StageID: StageIdentity}, []byte(request)); status != ring.ModuleStatusInvalidRequest {
			t.Fatal("mutation/malformed identity accepted")
		}
	}
	different := t.TempDir()
	if _, err := identity.Ensure(different, "kb"); err != nil {
		t.Fatal(err)
	}
	if _, err := NewHandler(different); err == nil {
		t.Fatal("conflicting role accepted")
	}
}
