package economizer

import (
	"path/filepath"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	auxWireVersion   uint16 = 1
	compactMagic     uint32 = 0x504d434a // "JCMP" little-endian
	recallMagic      uint32 = 0x4c435254 // "TRCL" little-endian
	statsMagic       uint32 = 0x41545354 // "TSTA" little-endian
	auxHeaderLen            = 12
	recallRequestLen        = 16
	statsResponseLen        = 72
	maxSpillDirLen          = 4096
	maxSpillRefLen          = 64
)

const (
	recallOK uint16 = iota
	recallInvalidRef
	recallExpired
)

func auxResponse(magic uint32, result uint16, payload []byte) []byte {
	w := wire.NewWriter(auxHeaderLen + len(payload))
	w.U32(magic)
	w.U16(auxWireVersion)
	w.U16(result)
	w.U32(uint32(len(payload)))
	w.Bytes(payload)
	return w.Buf
}

func handleJSONCompact(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) > JSONMaxInput {
		return auxResponse(compactMagic, uint16(JSONTooLarge), nil), ring.ModuleStatusOK
	}
	out, result := JSONCompact(request)
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	return auxResponse(compactMagic, uint16(result), out), ring.ModuleStatusOK
}

// Tool-recall requests are binary so paths and recalled output remain byte
// preserving. Layout: magic, version, reserved, dir length, ref length, bytes.
func handleToolRecall(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) < recallRequestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	rd := wire.NewReader(request, 0)
	if rd.U32() != recallMagic || rd.U16() != auxWireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	rd.Skip(2)
	dirLen := int(rd.U32())
	refLen := int(rd.U32())
	if dirLen <= 0 || dirLen > maxSpillDirLen || refLen <= 0 || refLen > maxSpillRefLen ||
		dirLen > len(request)-recallRequestLen || refLen != len(request)-recallRequestLen-dirLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	dir := rd.FixedStr(dirLen)
	ref := rd.FixedStr(refLen)
	if !filepath.IsAbs(dir) || filepath.Clean(dir) != dir || strings.IndexByte(dir, 0) >= 0 ||
		strings.IndexByte(ref, 0) >= 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if !TCRefValid(ref) {
		return auxResponse(recallMagic, recallInvalidRef, nil), ring.ModuleStatusOK
	}
	out, err := TCRecall(dir, ref)
	if err != nil {
		return auxResponse(recallMagic, recallExpired, nil), ring.ModuleStatusOK
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	return auxResponse(recallMagic, recallOK, []byte(out)), ring.ModuleStatusOK
}

func handleToolStats(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) != 0 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	totals := TCStatsSnapshot()
	values := [...]int64{
		totals.Recognized, totals.Applied, totals.AppliedRaw, totals.AppliedFinal,
		totals.FamilyTest, totals.FamilyDiag, totals.Recovered, totals.RecoveredBytes,
	}
	w := wire.NewWriter(statsResponseLen)
	w.U32(statsMagic)
	w.U16(auxWireVersion)
	w.U16(0)
	for _, value := range values {
		w.U64(uint64(value))
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	return w.Buf, ring.ModuleStatusOK
}
