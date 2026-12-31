package delegates

import (
	"encoding/binary"
	"testing"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

type permReq struct{ w wire.Writer }

func newPermReq(role string, defined bool) *permReq {
	r := &permReq{}
	r.w.U32(permissionsRequestMagic)
	r.w.U32(uint32(wireVersion))
	var flags uint32
	if defined {
		flags |= permFlagDefined
	}
	r.w.U32(flags)
	r.w.Str(role)
	return r
}

// definition appends role template frontmatter, which is what an operator wrote
// and what the caller found on disk.
func (r *permReq) definition(frontmatter string) *permReq {
	r.w.Str(frontmatter)
	return r
}

func (r *permReq) bytes() []byte { return r.w.Buf }

type decodedGrant struct {
	enforcedAt string
	scopes     []string
}

func decodePermissions(t *testing.T, b []byte) (map[string]decodedGrant, []string) {
	grants, unenforced, _ := decodePermissionsFull(t, b)
	return grants, unenforced
}

func decodePermissionsFull(t *testing.T, b []byte) (map[string]decodedGrant, []string, []string) {
	t.Helper()
	r := wire.NewReader(b, 0)
	if r.U32() != permissionsResponseMagic {
		t.Fatalf("bad response magic")
	}
	out := map[string]decodedGrant{}
	for n := r.Count(roleDefinitionMaxGrants); n > 0; n-- {
		name := r.Str(launchPlanMaxStringLen)
		out[name] = decodedGrant{enforcedAt: r.Str(launchPlanMaxStringLen), scopes: r.Strings(permissionsMaxScopes, launchPlanMaxStringLen)}
	}
	unenforced := r.Strings(roleDefinitionMaxGrants, launchPlanMaxStringLen)
	denied := r.Strings(64, launchPlanMaxStringLen)
	if !r.Done() {
		t.Fatalf("response has unread bytes")
	}
	return out, unenforced, denied
}

func TestPermissionsStageAnswersFromTheBuiltInTable(t *testing.T) {
	t.Parallel()
	response, status := handlePermissions(ring.ModuleInvocation{}, newPermReq("review", false).bytes())
	if status != ring.ModuleStatusOK {
		t.Fatalf("status %v", status)
	}
	grants, unenforced := decodePermissions(t, response)

	if len(grants) != 1 {
		t.Fatalf("review holds tools and nothing else, got %v", grants)
	}
	if got := grants[PermTools]; got.enforcedAt != string(EnforceTools) {
		t.Errorf("tools enforced at %q, want %q", got.enforcedAt, EnforceTools)
	}
	if len(unenforced) != 0 {
		t.Errorf("a built-in role has nothing unenforced, got %v", unenforced)
	}
}

// Scopes and the operator's enforcement point survive the trip.
func TestPermissionsStageCarriesScopesAndPoints(t *testing.T) {
	t.Parallel()
	request := newPermReq("custom", true).definition(`---
permissions:
  - name: repo_write
    scopes: [/srv/repo-a, /srv/repo-b]
  - name: deploy
    scopes: [staging]
    enforced_at: deploy-gate
---
`).bytes()

	response, status := handlePermissions(ring.ModuleInvocation{}, request)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status %v", status)
	}
	grants, unenforced := decodePermissions(t, response)

	write := grants[PermRepoWrite]
	if write.enforcedAt != string(EnforceMount) {
		t.Errorf("repo_write falls back to its built-in point, got %q", write.enforcedAt)
	}
	if len(write.scopes) != 2 || write.scopes[0] != "/srv/repo-a" {
		t.Errorf("scopes did not survive: %v", write.scopes)
	}

	deploy := grants["deploy"]
	if deploy.enforcedAt != "deploy-gate" {
		t.Errorf("the operator's point did not survive: %q", deploy.enforcedAt)
	}
	if len(unenforced) != 0 {
		t.Errorf("deploy names a point, so nothing is unenforced: %v", unenforced)
	}
}

// The answer the caller must not have to ask twice for.
func TestPermissionsStageReportsWhatNothingEnforces(t *testing.T) {
	t.Parallel()
	request := newPermReq("custom", true).definition("permissions:\n  - tools\n  - deploy\n").bytes()

	response, status := handlePermissions(ring.ModuleInvocation{}, request)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status %v", status)
	}
	grants, unenforced := decodePermissions(t, response)

	if len(unenforced) != 1 || unenforced[0] != "deploy" {
		t.Fatalf("unenforced = %v, want [deploy]", unenforced)
	}
	if _, held := grants["deploy"]; !held {
		t.Error("it is still held; only its enforcement is missing")
	}
}

// A definition granting nothing is a powerless role. No definition falls back to
// the built-in. The wire has to keep those apart.
func TestAnEmptyDefinitionIsNotTheSameAsNoDefinition(t *testing.T) {
	t.Parallel()
	empty, status := handlePermissions(ring.ModuleInvocation{},
		newPermReq("code", true).definition("permissions:\n").bytes())
	if status != ring.ModuleStatusOK {
		t.Fatalf("status %v", status)
	}
	if grants, _ := decodePermissions(t, empty); len(grants) != 0 {
		t.Errorf("an empty definition grants nothing, got %v", grants)
	}

	builtin, _ := handlePermissions(ring.ModuleInvocation{}, newPermReq("code", false).bytes())
	if grants, _ := decodePermissions(t, builtin); len(grants) == 0 {
		t.Error("no definition falls back to the built-in")
	}
}

func TestPermissionsStageRejectsMalformedRequests(t *testing.T) {
	t.Parallel()
	good := newPermReq("review", false).bytes()

	badMagic := append([]byte(nil), good...)
	binary.LittleEndian.PutUint32(badMagic[0:4], permissionsRequestMagic+1)

	badVersion := append([]byte(nil), good...)
	badVersion[4] = wireVersion + 1

	reservedSet := append([]byte(nil), good...)
	reservedSet[5] = 1

	unknownFlag := append([]byte(nil), good...)
	binary.LittleEndian.PutUint32(unknownFlag[8:12], permFlagsKnown|(1<<7))

	trailing := append(append([]byte(nil), good...), 0)

	truncatedDefinition := newPermReq("review", true).bytes()
	truncatedDefinition = append(truncatedDefinition, 0xff, 0xff, 0xff, 0xff)

	unreadable := newPermReq("review", true).
		definition("permissions:\n  - name: repo_write\n    scoped_to: /srv\n").bytes()

	for name, request := range map[string][]byte{
		"bad magic":      badMagic,
		"bad version":    badVersion,
		"reserved byte":  reservedSet,
		"unknown flag":   unknownFlag,
		"trailing bytes": trailing,
		"truncated":      good[:len(good)-1],
		"length ceiling": truncatedDefinition,
		"unreadable":     unreadable,
		"empty":          nil,
	} {
		if _, status := handlePermissions(ring.ModuleInvocation{}, request); status != ring.ModuleStatusInvalidRequest {
			t.Errorf("%s: want InvalidRequest, got %v", name, status)
		}
	}
}

func TestPermissionsStageHonoursCancellation(t *testing.T) {
	t.Parallel()
	request := newPermReq("review", false).bytes()
	if _, status := handlePermissions(ring.ModuleInvocation{DeadlineNS: 1}, request); status != ring.ModuleStatusCancelled {
		t.Errorf("want Cancelled, got %v", status)
	}
}
