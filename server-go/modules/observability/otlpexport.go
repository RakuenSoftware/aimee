package observability

import (
	"context"
	"errors"
	"fmt"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"go.opentelemetry.io/otel/attribute"
	"go.opentelemetry.io/otel/log"
	sdklog "go.opentelemetry.io/otel/sdk/log"
	"go.opentelemetry.io/otel/sdk/resource"
)

const ringOTLPScope = "github.com/RakuenSoftware/aimee/server-go/modules/observability"

const ringOTLPMaxBatch = 2048

type ringTelemetrySource interface {
	Available() uint64
	Peek(i uint64) []byte
	Release(n uint64)
}

type ringTelemetryReader interface {
	ringTelemetrySource
	Wait(time.Duration) (bool, error)
	Interrupt()
}

type ringLogCollect struct{ records []sdklog.Record }

func (c *ringLogCollect) OnEmit(_ context.Context, r *sdklog.Record) error {
	c.records = append(c.records, r.Clone())
	return nil
}
func (c *ringLogCollect) Enabled(context.Context, sdklog.EnabledParameters) bool { return true }
func (c *ringLogCollect) Shutdown(context.Context) error                         { return nil }
func (c *ringLogCollect) ForceFlush(context.Context) error                       { return nil }

type ringOTLPExporter struct {
	buf    *ringLogCollect
	logger log.Logger
	out    sdklog.Exporter
	now    func() time.Time
}

func newRingOTLPExporter(out sdklog.Exporter, res *resource.Resource) *ringOTLPExporter {
	buf := &ringLogCollect{}
	provider := sdklog.NewLoggerProvider(sdklog.WithProcessor(buf), sdklog.WithResource(res))
	return &ringOTLPExporter{buf: buf, logger: provider.Logger(ringOTLPScope), out: out, now: time.Now}
}

func (e *ringOTLPExporter) drain(ctx context.Context, src ringTelemetrySource) (uint64, error) {
	n := src.Available()
	if n == 0 {
		return 0, nil
	}
	if n > ringOTLPMaxBatch {
		n = ringOTLPMaxBatch
	}
	e.buf.records = e.buf.records[:0]
	observed := e.now()
	for i := uint64(0); i < n; i++ {
		e.logger.Emit(ctx, ringRecordToLog(src.Peek(i), observed))
	}
	if err := e.out.Export(ctx, e.buf.records); err != nil {
		return 0, err
	}
	src.Release(n)
	return n, nil
}

func ringFramePattern(flags uint16) string {
	switch {
	case flags&ring.FNotification != 0:
		return "notification"
	case flags&ring.FRequest != 0:
		return "request"
	case flags&ring.FReply != 0:
		return "reply"
	case flags&ring.FCancel != 0:
		return "cancel"
	}
	return "invalid"
}

func ringFramePlacement(flags uint16) string {
	switch {
	case flags&ring.FInline != 0:
		return "inline"
	case flags&ring.FArena != 0:
		return "arena"
	}
	return "none"
}

func ringRecordToLog(raw []byte, observed time.Time) log.Record {
	var out log.Record
	out.SetObservedTimestamp(observed)
	rec, err := ring.DecodeTelemetryRecord(raw)
	if err != nil {
		out.SetTimestamp(observed)
		out.SetEventName("ouro.ring.malformed")
		out.SetSeverity(log.SeverityError)
		out.SetBody(attribute.StringValue("malformed ring telemetry record"))
		return out
	}
	out.SetTimestamp(time.Unix(0, int64(rec.RealtimeNS)))
	if rec.Type == ring.TelemetryGap {
		out.SetEventName("ouro.ring.gap")
		out.SetSeverity(log.SeverityWarn)
		out.SetBody(attribute.StringValue("ring telemetry lost records"))
		out.AddAttributes(attribute.Int64("ouro.lost", int64(rec.Lost)))
		return out
	}
	f := rec.Frame
	control := f.HdrFlags&ring.FControl != 0
	out.SetEventName("ouro.ring.event")
	out.SetBody(attribute.StringValue("ring event"))
	out.SetSeverity(log.SeverityInfo)
	switch f.EventKind {
	case ring.KindOverflow, ring.KindProducerReaped, ring.KindCapabilityDenied:
		out.SetSeverity(log.SeverityWarn)
	}
	out.AddAttributes(
		attribute.Int64("ouro.seq", int64(f.Seq)),
		attribute.Int64("ouro.event.kind", int64(f.EventKind)),
		attribute.String("ouro.message.type", ringFramePattern(f.HdrFlags)),
		attribute.String("ouro.payload.placement", ringFramePlacement(f.HdrFlags)),
		attribute.Int64("ouro.payload.bytes", int64(f.PayloadLen)),
		attribute.Int64("ouro.principal_ref", int64(f.PrincipalRef)),
		attribute.Int64("ouro.source.handle", int64(f.SrcHandle)),
		attribute.Bool("ouro.control", control),
	)
	if f.CorrelationID != 0 {
		out.AddAttributes(attribute.Int64("ouro.correlation_id", int64(f.CorrelationID)))
	}
	if control {
		out.AddAttributes(attribute.Int64("ouro.destination.handle", int64(f.DstHandle)))
	}
	return out
}

func (e *ringOTLPExporter) Run(ctx context.Context, r ringTelemetryReader, report func(error)) error {
	stop := context.AfterFunc(ctx, r.Interrupt)
	defer stop()
	backoff := time.Duration(0)
	for ctx.Err() == nil {
		n, err := e.drain(ctx, r)
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			report(fmt.Errorf("export: %w", err))
			backoff = min(max(2*backoff, 100*time.Millisecond), 5*time.Second)
			timer := time.NewTimer(backoff)
			select {
			case <-ctx.Done():
				timer.Stop()
			case <-timer.C:
			}
			continue
		}
		backoff = 0
		if n > 0 {
			continue
		}
		if _, err := r.Wait(-1); err != nil {
			if errors.Is(err, ring.ErrEpoch) {
				return err
			}
			report(fmt.Errorf("wait: %w", err))
		}
	}
	return nil
}
