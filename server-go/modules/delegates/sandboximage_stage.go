package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Naming and describing the image a delegate's sandbox is built from.
//
// Two answers, together, because they are one decision: the Dockerfile text and
// the tag that names it. The tag is a hash OF that text, so computing them apart
// is how an image gets built under a name that describes different content --
// and the whole point of a content tag is that identical content resolves to the
// same tag and an already-built image is reused rather than rebuilt.
//
// The package and base names are an INJECTION BOUNDARY: they are interpolated
// into a Dockerfile that `docker build` then executes, with a network. That is
// why the validation lives with the rule that uses it rather than at the caller.

const (
	StageImageSpec uint32 = 13
	EventImageSpec uint32 = 6669

	imageSpecRequestMagic  uint32 = 0x51494d44 /* "DMIQ" */
	imageSpecResponseMagic uint32 = 0x53494d44 /* "DMIS" */
	imageSpecReqHeaderLen         = 16

	imageSpecBaseMax       = 512
	imageSpecPackageMax    = 256
	imageSpecMaxPackages   = 512
	imageSpecDockerfileMax = 1 << 20
)

// handleImageSpec renders the Dockerfile for a base plus packages, and the tag
// that names its content.
//
// A rejected base or package yields NOTHING, not a Dockerfile with the bad name
// dropped. Silently building a narrower image than was asked for would leave the
// delegate missing a tool with nothing to say why -- and quietly accepting the
// name is how the injection lands.
func handleImageSpec(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < imageSpecReqHeaderLen || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c := wire.NewReader(request, 0)
	if c.U32() != imageSpecRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	count := c.Count(imageSpecMaxPackages)
	c.Skip(4)
	if c.Bad() {
		return nil, ring.ModuleStatusInvalidRequest
	}

	base := c.Str(imageSpecBaseMax)
	packages := make([]string, 0, count)
	for i := 0; i < count; i++ {
		packages = append(packages, c.Str(imageSpecPackageMax))
	}
	// A Dockerfile the operator wrote and committed, carried whole. It is not
	// rendered from anything, so there is nothing here to validate -- but it
	// still has to be NAMED here, or the tag's shape exists in two places and
	// the same content resolves to two different names, which is precisely the
	// reuse the content tag is for.
	verbatim := c.Str(imageSpecDockerfileMax)
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if verbatim != "" && (base != "" || len(packages) > 0) {
		// Two descriptions of one image. Refuse rather than silently pick.
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	dockerfile := verbatim
	if dockerfile == "" {
		rendered, err := SandboxDockerfile(base, packages)
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		dockerfile = rendered
	}
	tag := SandboxContentTag(dockerfile)

	w := wire.NewWriter(12 + len(tag) + len(dockerfile))
	w.U32(imageSpecResponseMagic)
	w.U32(uint32(len(tag)))
	w.U32(uint32(len(dockerfile)))
	w.Buf = append(w.Buf, tag...)
	w.Buf = append(w.Buf, dockerfile...)
	return w.Buf, ring.ModuleStatusOK
}
