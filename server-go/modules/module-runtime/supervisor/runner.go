package supervisor

import (
	"context"
	"errors"
	"log"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// Module describes one managed child process.
type Module struct {
	ID         string
	Executable string
}

type runnerConfig struct {
	Socket       string
	Label        string
	EnvOverrides map[string]string
	RestartDelay time.Duration
	PollInterval time.Duration
}

func otlpLogsConfigured(overrides map[string]string) bool {
	for _, key := range []string{"OTEL_EXPORTER_OTLP_ENDPOINT", "OTEL_EXPORTER_OTLP_LOGS_ENDPOINT"} {
		if v, ok := overrides[key]; ok {
			if strings.TrimSpace(v) != "" {
				return true
			}
			continue
		}
		if strings.TrimSpace(os.Getenv(key)) != "" {
			return true
		}
	}
	return false
}

func delay(ctx context.Context, duration time.Duration) bool {
	timer := time.NewTimer(duration)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return false
	case <-timer.C:
		return true
	}
}

func runModules(ctx context.Context, cfg runnerConfig, modules []Module) error {
	if !filepath.IsAbs(cfg.Socket) {
		return errors.New("module bus socket must be absolute")
	}
	restartDelay := cfg.RestartDelay
	if restartDelay <= 0 {
		restartDelay = time.Second
	}
	pollInterval := cfg.PollInterval
	if pollInterval <= 0 {
		pollInterval = 100 * time.Millisecond
	}
	label := cfg.Label
	if label == "" {
		label = "supervisor"
	}

	var workers sync.WaitGroup
	for _, module := range modules {
		mod := module
		if mod.ID == "ring-telemetry" && !otlpLogsConfigured(cfg.EnvOverrides) {
			continue
		}
		workers.Add(1)
		go func() {
			defer workers.Done()
			backoff := restartDelay
			maxBackoff := max(restartDelay*30, 30*time.Second)
			for ctx.Err() == nil {
				for ctx.Err() == nil {
					info, err := os.Stat(cfg.Socket)
					if err == nil && info.Mode()&os.ModeSocket != 0 {
						break
					}
					if !delay(ctx, pollInterval) {
						return
					}
				}
				if ctx.Err() != nil {
					return
				}
				// Give foundational storage/memory modules a short head start before
				// background operators attach so they do not flood startup logs with
				// transient CAPABILITY_ABSENT probes.
				if mod.ID == "processing-operator" && !delay(ctx, 2*time.Second) {
					return
				}
				log.Printf("%s starting %s", label, mod.ID)
				started := time.Now()
				err := runChild(ctx, mod.Executable, cfg.Socket, cfg.EnvOverrides)
				if ctx.Err() != nil {
					return
				}
				uptime := time.Since(started)
				if uptime >= 30*time.Second {
					backoff = restartDelay
				}
				log.Printf("%s module %s exited after %s (%v); restarting in %s", label, mod.ID, uptime.Truncate(time.Millisecond), err, backoff)
				if !delay(ctx, backoff) {
					return
				}
				backoff = min(backoff*2, maxBackoff)
			}
		}()
	}
	workers.Wait()
	return nil
}
