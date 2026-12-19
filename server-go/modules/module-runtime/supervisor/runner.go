package supervisor

import (
	"context"
	"errors"
	"log"
	"os"
	"path/filepath"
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
		workers.Add(1)
		go func() {
			defer workers.Done()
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
				log.Printf("%s starting %s", label, mod.ID)
				err := runChild(ctx, mod.Executable, cfg.Socket, cfg.EnvOverrides)
				if ctx.Err() != nil {
					return
				}
				log.Printf("%s module %s exited (%v); restarting", label, mod.ID, err)
				if !delay(ctx, restartDelay) {
					return
				}
			}
		}()
	}
	workers.Wait()
	return nil
}
