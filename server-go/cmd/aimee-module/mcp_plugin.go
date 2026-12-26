package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"os"
	"strconv"

	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	mcpmodule "github.com/RakuenSoftware/aimee/server-go/modules/mcp"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

// mcpModuleConfig builds the process config for one MCP plugin instance.
//
// PRINCIPAL REF IS NOT ALLOCATED HERE, DELIBERATELY. Every other module carries
// a compile-time constant (7..28), which cannot work for a set whose membership
// is a deployment decision. Inventing an allocation -- hashing the instance name
// into a band, say -- would be inventing an AUTHORIZATION policy, and a
// collision there means two plugins sharing one grant. So the ref is supplied by
// whatever provisions the instance, and a module with no ref refuses to start
// rather than defaulting to something. Fail closed; the allocation scheme is its
// own decision.
//
// The plugin itself is NOT started here. Attaching a plugin means running
// third-party code, and the supply-chain gate that covers aimee.yaml-declared
// MCP clients (the OSV scan in src/cmd_mcp.c, plus permission and egress
// admission) does not yet cover module-hosted ones. Until it does, this module
// serves its stages with no plugin attached: it declares zero commands and
// answers CapabilityAbsent. That is a working, inert module -- not a gap left
// open.
func mcpModuleConfig(ctx context.Context, config ring.ModuleProcessConfig, moduleBusSocket,
	name, instance string) (ring.ModuleProcessConfig, bool) {
	if instance == "" {
		log.Printf("mcp module: executable names no instance (want aimee-module-mcp-NAME)")
		return ring.ModuleProcessConfig{}, false
	}
	// The permission ceiling is what this instance may do at most. Unset means
	// `read` -- the least privilege -- matching plugin_permission_from_str().
	ceiling := mcpmodule.ParsePermission(os.Getenv("AIMEE_MCP_PLUGIN_PERMISSION"))
	module := mcpmodule.New(instance, ceiling)
	if module.Group() == "" {
		log.Printf("mcp module: instance %q has no usable command group", instance)
		return ring.ModuleProcessConfig{}, false
	}
	ref, err := principalRefFromEnv()
	if err != nil {
		log.Printf("mcp module %s: %v", name, err)
		return ring.ModuleProcessConfig{}, false
	}
	// The kinds come from the ref, not from a second environment variable. An
	// independently supplied base is a second allocation authority for one
	// namespace, which is exactly how the old range came to squat postgres's
	// kinds; see the derivation comment in modules/mcp.
	invoke, declare, err := mcpmodule.EventKinds(ref)
	if err != nil {
		log.Printf("mcp module %s: %v", name, err)
		return ring.ModuleProcessConfig{}, false
	}
	if err := checkLegacyEventBase(invoke); err != nil {
		log.Printf("mcp module %s: %v", name, err)
		return ring.ModuleProcessConfig{}, false
	}

	config.ModuleName = name
	config.PrincipalRef = ref
	config.Stages = []ring.ModuleStage{
		{EventKind: invoke, StageID: mcpmodule.StageInvoke},
		{EventKind: declare, StageID: mcpmodule.StageDeclareCommands},
	}
	config.Handler = module.Handle
	module.SetEgressClient(moduleEgress(ctx, moduleBusSocket, ref+egress.PluginClientOffset))

	// The plugin is RECORDED, not started.
	//
	// Starting it executes third-party code, so it waits for the daemon's
	// admission verdict -- the same OSV malware gate that has always guarded an
	// aimee.yaml-declared MCP server (mcp_osv_gate.c, shared by both paths).
	// With no argv the module runs inert: it serves its stages, declares zero
	// commands, and answers CapabilityAbsent.
	if argv := pluginArgvFromEnv(); len(argv) > 0 {
		module.SetPending(argv, os.Getenv("AIMEE_MCP_PLUGIN_CWD"), ceiling)
		log.Printf("%s: plugin recorded, awaiting admission (ceiling %s)", name, ceiling)
	}
	if ctx != nil {
		// Reap the plugin on shutdown rather than orphaning it.
		go func() {
			<-ctx.Done()
			module.Detach()
		}()
	}
	return config, true
}

// pluginArgvFromEnv reads the plugin command line as a JSON array.
//
// JSON rather than a shell string so an argument containing a space is exact:
// splitting on whitespace is how a path with a space becomes two broken
// arguments, and the failure shows up as "plugin did not start" with no clue.
func pluginArgvFromEnv() []string {
	raw := os.Getenv("AIMEE_MCP_PLUGIN_ARGV")
	if raw == "" {
		return nil
	}
	var argv []string
	if err := json.Unmarshal([]byte(raw), &argv); err != nil {
		log.Printf("AIMEE_MCP_PLUGIN_ARGV is not a JSON array of strings: %v", err)
		return nil
	}
	if len(argv) == 0 || argv[0] == "" {
		log.Printf("AIMEE_MCP_PLUGIN_ARGV names no executable")
		return nil
	}
	return argv
}

// checkLegacyEventBase rejects an instance still carrying the retired
// AIMEE_MODULE_EVENT_BASE variable when it disagrees with the ref-derived kinds.
//
// Kinds are now derived from the principal ref, so the variable is obsolete. It
// is not merely ignored: a deployment provisioned under the old scheme has a
// .grant whose `serve=` list names the OLD kinds, and those kinds sit in the
// blocks belonging to postgres, kb_store and aimeecontract. Starting such an instance would
// either be denied at attach or, worse, win the race and deny a core module.
// Failing here with a pointer to re-provisioning is the safe outcome.
func checkLegacyEventBase(invoke uint32) error {
	raw := os.Getenv("AIMEE_MODULE_EVENT_BASE")
	if raw == "" {
		return nil
	}
	base, err := strconv.ParseUint(raw, 10, 32)
	if err != nil {
		return fmt.Errorf("AIMEE_MODULE_EVENT_BASE=%q is not a 32-bit id", raw)
	}
	if uint32(base) == invoke {
		return nil // agrees with the derivation; harmless leftover
	}
	return fmt.Errorf("AIMEE_MODULE_EVENT_BASE=%d is stale: event kinds are now derived "+
		"from the principal ref (this instance's invoke kind is %d). Re-run "+
		"scripts/provision-plugin-module.py for this instance to rewrite its .grant",
		base, invoke)
}

// principalRefFromEnv reads the instance's provisioned principal reference.
func principalRefFromEnv() (uint32, error) {
	raw := os.Getenv("AIMEE_MODULE_PRINCIPAL_REF")
	if raw == "" {
		return 0, errors.New("AIMEE_MODULE_PRINCIPAL_REF is not set; an instanced module " +
			"cannot allocate its own authorization identity")
	}
	ref, err := strconv.ParseUint(raw, 10, 32)
	if err != nil || ref == 0 {
		return 0, fmt.Errorf("AIMEE_MODULE_PRINCIPAL_REF=%q is not a positive 32-bit id", raw)
	}
	return uint32(ref), nil
}
