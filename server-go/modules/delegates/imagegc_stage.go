package delegates

import (
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// Which built sandbox images may be deleted.
//
// The whole inventory goes over at once, because the decision is positional:
// "keep the keep_min most recent" cannot be answered one image at a time. A
// per-image call would force the caller to do the ordering, which is the part
// most likely to be got wrong and the part with no local symptom when it is.

const (
	StageImageGC uint32 = 16
	EventImageGC uint32 = 6672

	imageGCRequestMagic  uint32 = 0x51434744 /* "DGCQ" */
	imageGCResponseMagic uint32 = 0x53434744 /* "DGCS" */
	imageGCReqHeaderLen         = 32

	imageGCMaxImages = 4096
	imageGCStringMax = 512
)

// handleImageGC returns one verdict per image, in the order they were sent.
func handleImageGC(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < imageGCReqHeaderLen || request[4] != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c := wire.NewReader(request, 0)
	if c.U32() != imageGCRequestMagic {
		return nil, ring.ModuleStatusInvalidRequest
	}
	c.Skip(4)
	count := c.Count(imageGCMaxImages)
	keepMin := int(c.I32())
	now := int64(c.U64())
	maxAge := int64(c.U64())
	if c.Bad() {
		return nil, ring.ModuleStatusInvalidRequest
	}

	images := make([]SandboxImage, 0, count)
	for i := 0; i < count; i++ {
		inUse := c.U32() == 1
		tagLen := c.Count(imageGCStringMax)
		createdLen := c.Count(imageGCStringMax)
		images = append(images, SandboxImage{
			Tag:       c.FixedStr(tagLen),
			CreatedAt: c.FixedStr(createdLen),
			InUse:     inUse,
		})
	}
	if !c.Done() {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	verdicts := JudgeSandboxImages(images, now, keepMin, maxAge)

	total := 8
	for _, v := range verdicts {
		total += 8 + len(v.Reason)
	}
	w := wire.NewWriter(total)
	w.U32(imageGCResponseMagic)
	w.U32(uint32(len(verdicts)))
	for _, v := range verdicts {
		w.BoolU32(v.Remove)
		w.Str(v.Reason)
	}
	return w.Buf, ring.ModuleStatusOK
}
