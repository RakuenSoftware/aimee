//go:build linux

package main

import "github.com/RakuenSoftware/ouroboros-ring/go/ring"

func hardenEgressCredentialOwner() error {
	return ring.HardenProcessNonDumpable()
}

func installModuleNetworkGuard() error {
	return ring.InstallModuleNetworkGuard()
}
