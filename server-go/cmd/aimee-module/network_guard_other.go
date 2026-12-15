//go:build !linux

package main

import "github.com/RakuenSoftware/ouroboros-ring/go/ring"

func installModuleNetworkGuard() error {
	return ring.InstallModuleNetworkGuard()
}

func hardenEgressCredentialOwner() error {
	return ring.HardenProcessNonDumpable()
}
