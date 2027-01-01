// Package benchmarks implements the benchmarks process wire contract.
package benchmarks

import (
	"math"
	"sort"

	"github.com/RakuenSoftware/aimee/server-go/internal/retrievalmetrics"
	modulewire "github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/wire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventRun     uint32 = 10497
	StageRun     uint32 = 1
	EventLatency uint32 = 10498
	StageLatency uint32 = 2

	requestMagic         uint32 = 0x51524942
	responseMagic        uint32 = 0x53524942
	wireVersion          uint32 = 1
	maxResults                  = 32
	requestRetrievedOff         = 24
	requestRelevantOff          = 280
	requestLen                  = 536
	responseLen                 = 32
	latencyRequestMagic  uint32 = 0x51524c42
	latencyResponseMagic uint32 = 0x53524c42
	maxLatencies                = 512
	latencyValuesOff            = 16
	latencyRequestLen           = 4112
	latencyResponseLen          = 56
)

func handleScore(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) != requestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != requestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	k := r.Count(maxResults)
	retrievedCount := r.Count(maxResults)
	relevantCount := r.Count(maxResults)
	if r.Bad() || k == 0 || r.U32() != 0 ||
		!modulewire.ZeroPadding(request[requestRetrievedOff+retrievedCount*8:requestRelevantOff]) ||
		!modulewire.ZeroPadding(request[requestRelevantOff+relevantCount*8:]) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	retrieved := make([]int64, retrievedCount)
	for index := range retrieved {
		retrieved[index] = int64(r.U64())
	}
	r = modulewire.NewReader(request, requestRelevantOff)
	relevant := make([]int64, relevantCount)
	for index := range relevant {
		relevant[index] = int64(r.U64())
	}
	mrr, ndcg, recall := retrievalmetrics.Score(retrieved, relevant, k)
	w := modulewire.NewWriter(responseLen)
	w.U32(responseMagic)
	w.U32(wireVersion)
	w.U64(math.Float64bits(mrr))
	w.U64(math.Float64bits(ndcg))
	w.U64(math.Float64bits(recall))
	return w.Buf, ring.ModuleStatusOK
}

func nearestRank(sorted []float64, percentile float64) float64 {
	index := int(percentile/100*float64(len(sorted)-1) + 0.5)
	return sorted[index]
}

func handleLatency(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if len(request) != latencyRequestLen {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := modulewire.NewReader(request, 0)
	if r.U32() != latencyRequestMagic || r.U32() != wireVersion {
		return nil, ring.ModuleStatusInvalidRequest
	}
	count := r.Count(maxLatencies)
	if r.Bad() || count == 0 || r.U32() != 0 || !modulewire.ZeroPadding(request[latencyValuesOff+count*8:]) {
		return nil, ring.ModuleStatusInvalidRequest
	}
	latencies := make([]float64, count)
	for index := range latencies {
		latencies[index] = math.Float64frombits(r.U64())
		if math.IsNaN(latencies[index]) || math.IsInf(latencies[index], 0) || latencies[index] < 0 {
			return nil, ring.ModuleStatusInvalidRequest
		}
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}

	sort.Float64s(latencies)
	values := [...]float64{
		nearestRank(latencies, 50),
		nearestRank(latencies, 95),
		nearestRank(latencies, 99),
		latencies[0],
		latencies[len(latencies)-1],
	}
	w := modulewire.NewWriter(latencyResponseLen)
	w.U32(latencyResponseMagic)
	w.U32(wireVersion)
	w.U32(uint32(count))
	w.U32(0)
	for _, value := range values {
		w.U64(math.Float64bits(value))
	}
	return w.Buf, ring.ModuleStatusOK
}

// Handle calculates deterministic benchmark summaries for bounded inputs.
func Handle(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	switch invocation.StageID {
	case StageRun:
		return handleScore(invocation, request)
	case StageLatency:
		return handleLatency(invocation, request)
	case StageAblation:
		return handleAblation(invocation, request)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
}
