package main

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"syscall"
	"time"
)

var errMemoryAccountActivation = errors.New("private memory account activation unavailable")

var memoryActivateHelperCandidates = []string{
	"/usr/local/bin/aimee-memory-activate-account",
	"/usr/bin/aimee-memory-activate-account",
}

func resolveMemoryActivateHelper() (string, error) {
	for _, helper := range memoryActivateHelperCandidates {
		info, err := os.Lstat(helper)
		if err != nil {
			continue
		}
		if !info.Mode().IsRegular() || info.Mode().Perm()&0o022 != 0 {
			return "", errMemoryAccountActivation
		}
		st, ok := info.Sys().(*syscall.Stat_t)
		if !ok || st.Uid != 0 {
			return "", errMemoryAccountActivation
		}
		return helper, nil
	}
	return "", errMemoryAccountActivation
}

func invokeMemoryAccountActivation(args ...string) error {
	// A non-container/disabled-memory installation retains its existing account
	// behavior. A managed Native installation must complete its explicit grant.
	if _, err := os.Stat("/opt/aims-memory/server/etc/database.json"); errors.Is(err, os.ErrNotExist) {
		return nil
	} else if err != nil {
		return errMemoryAccountActivation
	}
	helper, err := resolveMemoryActivateHelper()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	// Passwords and native grants never enter argv; the root helper atomically
	// commits a single-owner activation roster.
	if err := exec.CommandContext(ctx, helper, args...).Run(); err != nil {
		return errMemoryAccountActivation
	}
	return nil
}

func activateNativeMemoryAccount(username string) error {
	return invokeMemoryAccountActivation(username)
}

func activateTrustedProxyMemoryAccount(username string) error {
	return invokeMemoryAccountActivation("--trusted-proxy", username)
}

func (p *pamAccounts) ActivateMemoryAccount(username string) error {
	if p.activateMemory != nil {
		return p.activateMemory(username)
	}
	return nil
}
