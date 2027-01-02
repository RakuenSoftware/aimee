// Command aimee-module is a multicall executable for isolated Go module processes.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"math"
	"os"
	"os/signal"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"strconv"
	"strings"
	"syscall"

	"github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	aimeeprocess "github.com/RakuenSoftware/aimee/server-go/modules/aimee/process"
	"github.com/RakuenSoftware/aimee/server-go/modules/benchmarks"
	controlweb "github.com/RakuenSoftware/aimee/server-go/modules/control-web"
	"github.com/RakuenSoftware/aimee/server-go/modules/delegates"
	"github.com/RakuenSoftware/aimee/server-go/modules/economizer"
	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	executionpolicy "github.com/RakuenSoftware/aimee/server-go/modules/execution-policy"
	modulegit "github.com/RakuenSoftware/aimee/server-go/modules/git"
	"github.com/RakuenSoftware/aimee/server-go/modules/governance"
	kbrole "github.com/RakuenSoftware/aimee/server-go/modules/kb"
	kbsynthesis "github.com/RakuenSoftware/aimee/server-go/modules/kb-synthesis"
	"github.com/RakuenSoftware/aimee/server-go/modules/learning"
	memoryadapter "github.com/RakuenSoftware/aimee/server-go/modules/memory/adapter"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/identity"
	"github.com/RakuenSoftware/aimee/server-go/modules/observability"
	"github.com/RakuenSoftware/aimee/server-go/modules/postgres"
	"github.com/RakuenSoftware/aimee/server-go/modules/postgres/storage"
	"github.com/RakuenSoftware/aimee/server-go/modules/providers"
	responsecomposition "github.com/RakuenSoftware/aimee/server-go/modules/response-composition"
	reverseengineering "github.com/RakuenSoftware/aimee/server-go/modules/reverse-engineering"
	"github.com/RakuenSoftware/aimee/server-go/modules/roundtable"
	"github.com/RakuenSoftware/aimee/server-go/modules/routing"
	runtimeweb "github.com/RakuenSoftware/aimee/server-go/modules/runtime-web"
	"github.com/RakuenSoftware/aimee/server-go/modules/sandbox"
	serverrole "github.com/RakuenSoftware/aimee/server-go/modules/server"
	"github.com/RakuenSoftware/aimee/server-go/modules/skills"
	moduletools "github.com/RakuenSoftware/aimee/server-go/modules/tools"
	"github.com/RakuenSoftware/aimee/server-go/modules/translation"
	"github.com/RakuenSoftware/aimee/server-go/modules/workspace"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

var errUsage = errors.New("usage: aimee-module-NAME DAEMON_MODULE_BUS_SOCKET")

func staticModuleConfig(name string, config ring.ModuleProcessConfig) (ring.ModuleProcessConfig, bool) {
	config.ModuleName = name
	switch name {
	case "translation":
		config.PrincipalRef = translation.PrincipalRef
		config.Stages = []ring.ModuleStage{
			{EventKind: translation.EventTranslateRequest, StageID: translation.StageTranslateRequest},
			{EventKind: translation.EventTranslateResponse, StageID: translation.StageTranslateResponse},
			{EventKind: translation.EventTranslateStreamDelta, StageID: translation.StageTranslateStreamDelta},
		}
		config.Handler = translation.Handle
	case "learning":
		config.PrincipalRef = 8
		config.Stages = []ring.ModuleStage{{EventKind: learning.EventKind, StageID: learning.StageObserve}, {EventKind: learning.EventExperience, StageID: learning.StageExperience}, {EventKind: learning.EventExecution, StageID: learning.StageExecution}, {EventKind: learning.EventEvalSynthesis, StageID: learning.StageEvalSynthesis}, {EventKind: learning.EventAttribution, StageID: learning.StageAttribution}, {EventKind: learning.EventApproach, StageID: learning.StageApproach}}
		config.Handler = learning.Handle
	case "routing":
		config.PrincipalRef = 9
		config.Stages = []ring.ModuleStage{{EventKind: routing.EventKind, StageID: routing.StageSelect}, {EventKind: routing.EventPlan, StageID: routing.StagePlan}}
		config.Handler = routing.Handle
	case "tools":
		config.PrincipalRef = 11
		config.Stages = []ring.ModuleStage{{EventKind: moduletools.EventKind, StageID: moduletools.StageDispatch}, {EventKind: moduletools.EventActionResource, StageID: moduletools.StageActionResource}, {EventKind: moduletools.EventLSPBridge, StageID: moduletools.StageLSPBridge}, {EventKind: moduletools.EventOSVCheck, StageID: moduletools.StageOSVCheck}, {EventKind: moduletools.EventSchemaSanitize, StageID: moduletools.StageSchemaSanitize}, {EventKind: moduletools.EventArgsCanonicalize, StageID: moduletools.StageArgsCanonicalize}}
		config.Handler = moduletools.Handle
	case "workspace":
		config.PrincipalRef = 12
		config.Stages = []ring.ModuleStage{
			{EventKind: workspace.EventKind, StageID: workspace.StageAccess},
			{EventKind: workspace.EventRunner, StageID: workspace.StageRunner},
			{EventKind: workspace.EventRunnerIO, StageID: workspace.StageRunnerIO},
			{EventKind: workspace.EventManifestParse, StageID: workspace.StageManifestParse},
		}
		config.Handler = workspace.Handle
	case "egress":
		config.PrincipalRef = egress.PrincipalRef
		config.Stages = []ring.ModuleStage{
			{EventKind: egress.EventAuthorize, StageID: egress.StageAuthorize},
			{EventKind: egress.EventHTTP, StageID: egress.StageHTTP},
			{EventKind: egress.EventSSEOpen, StageID: egress.StageSSEOpen},
			{EventKind: egress.EventSSESend, StageID: egress.StageSSESend},
			{EventKind: egress.EventSSERecv, StageID: egress.StageSSERecv},
			{EventKind: egress.EventSSEClose, StageID: egress.StageSSEClose},
			{EventKind: egress.EventCredentialKey, StageID: egress.StageCredentialKey},
		}
		config.Handler = egress.NewHandler()
	case "skills":
		config.PrincipalRef = 14
		config.Stages = []ring.ModuleStage{
			{EventKind: skills.EventKind, StageID: skills.StageContext},
			{EventKind: skills.EventTrigger, StageID: skills.StageTrigger},
			{EventKind: skills.EventLint, StageID: skills.StageLint},
			{EventKind: skills.EventEval, StageID: skills.StageEval},
			{EventKind: skills.EventPoison, StageID: skills.StagePoison},
		}
		config.Handler = skills.Handle
	case "response-composition":
		config.PrincipalRef = 15
		config.Stages = []ring.ModuleStage{
			{EventKind: responsecomposition.EventKind, StageID: responsecomposition.StageCompose},
			{EventKind: responsecomposition.EventCompletion, StageID: responsecomposition.StageCompletion},
		}
		config.Handler = responsecomposition.Handle
	case "execution-policy":
		config.PrincipalRef = 17
		config.Stages = []ring.ModuleStage{{EventKind: executionpolicy.EventTool, StageID: executionpolicy.StageTool}}
		config.Handler = executionpolicy.Handle
	case "governance":
		config.PrincipalRef = 19
		config.Stages = []ring.ModuleStage{{EventKind: governance.EventEvaluate, StageID: governance.StageEvaluate}}
		config.Handler = governance.Handle
	case "kb-synthesis":
		config.PrincipalRef = 22
		config.Stages = []ring.ModuleStage{{EventKind: kbsynthesis.EventGrounding, StageID: kbsynthesis.StageGrounding}}
		config.Handler = kbsynthesis.Handle
	case "runtime-web":
		config.PrincipalRef = 23
		config.Stages = []ring.ModuleStage{{EventKind: runtimeweb.EventClassify, StageID: runtimeweb.StageClassify}}
		config.Handler = runtimeweb.Handle
	case "control-web":
		config.PrincipalRef = 24
		config.Stages = []ring.ModuleStage{{EventKind: controlweb.EventAuthorize, StageID: controlweb.StageAuthorize}}
		config.Handler = controlweb.Handle
	case "benchmarks":
		config.PrincipalRef = 25
		config.Stages = []ring.ModuleStage{
			{EventKind: benchmarks.EventRun, StageID: benchmarks.StageRun},
			{EventKind: benchmarks.EventLatency, StageID: benchmarks.StageLatency},
			{EventKind: benchmarks.EventAblation, StageID: benchmarks.StageAblation},
		}
		config.Handler = benchmarks.Handle
	case "reverse-engineering":
		config.PrincipalRef = reverseengineering.PrincipalRef
		config.Stages = []ring.ModuleStage{
			{EventKind: reverseengineering.EventCommand, StageID: reverseengineering.StageCommand},
			{EventKind: reverseengineering.EventDescribeCommands, StageID: ring.StageDescribeCommands},
		}
		config.Handler = reverseengineering.NewHandler()
	default:
		return ring.ModuleProcessConfig{}, false
	}
	return config, true
}

func statefulModuleConfig(ctx context.Context, name, moduleBusSocket string, config ring.ModuleProcessConfig) (ring.ModuleProcessConfig, bool) {
	switch name {
	case "memory":
		config.ModuleName = name
		config.PrincipalRef = 7
		return config, false
	case "providers":
		config.ModuleName = name
		config.PrincipalRef = providers.PrincipalRef
		config.Stages = []ring.ModuleStage{
			{EventKind: providers.EventResolve, StageID: providers.StageResolve},
			{EventKind: providers.EventValidate, StageID: providers.StageValidate},
			{EventKind: providers.EventManage, StageID: providers.StageManage},
			{EventKind: providers.EventBedrockPolicy, StageID: providers.StageBedrockPolicy},
		}
		handler, err := providers.NewProcessHandler(ctx, moduleBusSocket, sandboxHome())
		if err != nil {
			log.Printf("providers unavailable: %v", err)
			return config, false
		}
		config.Handler = handler
	case "delegates":
		config.ModuleName = name
		config.PrincipalRef = 10
		config.Stages = []ring.ModuleStage{
			{EventKind: delegates.EventKind, StageID: delegates.StageInvoke},
			{EventKind: delegates.EventCapabilities, StageID: delegates.StageCapabilities},
			{EventKind: delegates.EventChain, StageID: delegates.StageChain},
			{EventKind: delegates.EventPaths, StageID: delegates.StagePaths},
			{EventKind: delegates.EventHandoff, StageID: delegates.StageHandoff},
			{EventKind: delegates.EventRescue, StageID: delegates.StageRescue},
			{EventKind: delegates.EventVerify, StageID: delegates.StageVerify},
			{EventKind: delegates.EventEconomics, StageID: delegates.StageEconomics},
			{EventKind: delegates.EventPatchCoord, StageID: delegates.StagePatchCoord},
			{EventKind: delegates.EventRolePolicy, StageID: delegates.StageRolePolicy},
			{EventKind: delegates.EventWorktreePlan, StageID: delegates.StageWorktreePlan},
			{EventKind: delegates.EventLaunchArgs, StageID: delegates.StageLaunchArgs},
			{EventKind: delegates.EventImageSpec, StageID: delegates.StageImageSpec},
			{EventKind: delegates.EventIsolation, StageID: delegates.StageIsolation},
			{EventKind: delegates.EventPermissions, StageID: delegates.StagePermissions},
			{EventKind: delegates.EventImageGC, StageID: delegates.StageImageGC},
			{EventKind: delegates.EventRouteFilter, StageID: delegates.StageRouteFilter},
			{EventKind: delegates.EventNoopWrite, StageID: delegates.StageNoopWrite},
			{EventKind: delegates.EventLaunchPlan, StageID: delegates.StageLaunchPlan},
			{EventKind: delegates.EventReviewEvidence, StageID: delegates.StageReviewEvidence},
			{EventKind: delegates.EventNamedFileDrift, StageID: delegates.StageNamedFileDrift},
			{EventKind: delegates.EventGroupPlan, StageID: delegates.StageGroupPlan},
			{EventKind: delegates.EventLiveness, StageID: delegates.StageLiveness},
			{EventKind: delegates.EventExitClassify, StageID: delegates.StageExitClassify},
			{EventKind: delegates.EventSweepEval, StageID: delegates.StageSweepEval},
		}
		var httpTransport delegates.HTTPTransport
		if transport := moduleEgress(ctx, moduleBusSocket, egress.DelegatesClientRef); transport != nil {
			httpTransport = delegateEgressAdapter{client: transport}
		}
		hostHandler, err := delegates.NewProcessHandlerWithHTTP(ctx, moduleBusSocket, httpTransport)
		if err != nil {
			log.Printf("delegate execution unavailable: %v", err)
			config.Handler = delegates.NewHandler(nil)
		} else {
			config.Handler = hostHandler
		}
	case "git":
		config.ModuleName = name
		config.PrincipalRef = 13
		config.Stages = []ring.ModuleStage{
			{EventKind: modulegit.EventKind, StageID: modulegit.StageOperation},
			{EventKind: modulegit.EventRefValidate, StageID: modulegit.StageRefValidate},
			{EventKind: modulegit.EventCIGrade, StageID: modulegit.StageCIGrade},
			{EventKind: modulegit.EventForgeRequest, StageID: modulegit.StageForgeRequest},
			{EventKind: modulegit.EventCredResolve, StageID: modulegit.StageCredResolve},
			{EventKind: modulegit.EventVerifyRun, StageID: modulegit.StageVerifyRun},
			{EventKind: modulegit.EventPRWatch, StageID: modulegit.StagePRWatch},
			{EventKind: modulegit.EventVerifySelect, StageID: modulegit.StageVerifySelect},
			{EventKind: modulegit.EventVerifyConfigParse, StageID: modulegit.StageVerifyConfigParse},
		}
		config.Handler = modulegit.NewHandler(moduleEgress(ctx, moduleBusSocket, egress.GitClientRef))
	case "roundtable":
		config.ModuleName = name
		config.PrincipalRef = 21
		// Deliberate and chunk planning need nothing but their arguments, so both
		// are declared unconditionally. Review is appended below only when this
		// process can actually convene one.
		config.Stages = []ring.ModuleStage{
			{EventKind: roundtable.EventDeliberate, StageID: roundtable.StageDeliberate},
			{EventKind: roundtable.EventChunkPlan, StageID: roundtable.StageChunkPlan},
			{EventKind: roundtable.EventPipelineEval, StageID: roundtable.StagePipelineEval},
			{EventKind: roundtable.EventPresetValidate, StageID: roundtable.StagePresetValidate},
			{EventKind: roundtable.EventCaptureParse, StageID: roundtable.StageCaptureParse},
		}
		config.Handler = roundtable.Handle
		// Deliberate is a pure rubric and always available. Review convenes real
		// agents, so it is served only when this process can actually reach the
		// delegates module and the saved roundtables. Declaring the stage anyway
		// would make an unreachable review look like a failing one; leaving it
		// undeclared makes the daemon report the module as not serving that kind,
		// which is what is true.
		if reviewer, err := roundtableReviewer(ctx, moduleBusSocket); err != nil {
			log.Printf("roundtable review stage unavailable: %v", err)
		} else {
			config.Stages = append(config.Stages,
				ring.ModuleStage{EventKind: roundtable.EventReview, StageID: roundtable.StageReview})
			config.Handler = roundtable.NewHandler(reviewer)
		}
	case "sandbox":
		config.ModuleName = name
		config.PrincipalRef = 26
		config.Stages = []ring.ModuleStage{
			{EventKind: sandbox.EventObserve, StageID: sandbox.StageObserve},
			{EventKind: sandbox.EventLoad, StageID: sandbox.StageLoad},
			{EventKind: sandbox.EventProxyRequest, StageID: sandbox.StageProxyRequest},
			{EventKind: sandbox.EventProxyAddress, StageID: sandbox.StageProxyAddress},
		}
		// The learned store lives under AIMEE_HOME. Unlike roundtable's review
		// stage -- which needs a resource plane that may genuinely be absent --
		// a home always resolves, so both stages are unconditional and the same
		// fallback the WFE uses applies here.
		store, err := sandbox.NewStore(sandboxHome())
		if err != nil {
			log.Printf("sandbox stages unavailable: %v", err)
			return ring.ModuleProcessConfig{}, false
		}
		config.Handler = sandbox.NewHandler(store)
	case "economizer":
		// Final request admission is on the provider dispatch path. The ring
		// wakes the process for each request (doorbell, ring D13), so it no
		// longer trades idle wakeups for latency with a 1ms poll ceiling.
		config.ModuleName = name
		config.PrincipalRef = 27
		config.Stages = []ring.ModuleStage{
			{EventKind: economizer.EventReduce, StageID: economizer.StageReduce},
			{EventKind: economizer.EventJSONCompact, StageID: economizer.StageJSONCompact},
			{EventKind: economizer.EventToolRecall, StageID: economizer.StageToolRecall},
			{EventKind: economizer.EventToolStats, StageID: economizer.StageToolStats},
			{EventKind: economizer.EventRecordBuild, StageID: economizer.StageRecordBuild},
			{EventKind: economizer.EventPostStatus, StageID: economizer.StagePostStatus},
			{EventKind: economizer.EventStats, StageID: economizer.StageStats},
			{EventKind: economizer.EventRequestBudget, StageID: economizer.StageRequestBudget},
			{EventKind: economizer.EventTaskCost, StageID: economizer.StageTaskCost},
		}
		// Per-conversation reducer state is the module's own, kept in DB1 over
		// the bus. An unreachable store is not a failure mode before serving:
		// the module reduces without warming up.
		config.Handler = economizer.NewHandlerWithStore(
			economizerStore(ctx, moduleBusSocket))
	case "server", "kb":
		config.ModuleName = name
		var err error
		if name == "server" {
			config.PrincipalRef = serverrole.PrincipalRef
			config.Stages = []ring.ModuleStage{
				{EventKind: serverrole.EventIdentity, StageID: serverrole.StageIdentity},
				{EventKind: serverrole.EventOtelExport, StageID: serverrole.StageOtelExport},
			}
			config.Handler, err = serverrole.NewHandler(os.Getenv("AIMEE_HOME"))
		} else {
			config.PrincipalRef = kbrole.PrincipalRef
			config.Stages = []ring.ModuleStage{
				{EventKind: kbrole.EventIdentity, StageID: kbrole.StageIdentity},
				{EventKind: kbrole.EventCSSAnalyze, StageID: kbrole.StageCSSAnalyze},
				{EventKind: kbrole.EventCSSRenderCompare, StageID: kbrole.StageCSSRenderCompare},
				{EventKind: kbrole.EventCodeExtract, StageID: kbrole.StageCodeExtract},
			}
			config.Handler, err = kbrole.NewHandler(os.Getenv("AIMEE_HOME"))
		}
		if err != nil {
			log.Printf("%s composition unavailable: %v", name, err)
			return config, false
		}
	case "postgres":
		config.ModuleName = name
		config.PrincipalRef = 28
		// PostgreSQL owns health, typed SQL, and host session transport. The SQL stage
		// ultimately lands on: aimee keeps no database and reaches PostgreSQL
		// through here. Before it existed the store module attached, built its
		// client, found nothing serving 11266 and exited -- which read as "the
		// store is absent" on a system where every other part had been written.
		config.Stages = []ring.ModuleStage{
			{EventKind: postgres.EventHealth, StageID: postgres.StageHealth},
			{EventKind: postgres.EventSQL, StageID: postgres.StageSQL},
			{EventKind: postgres.EventSession, StageID: postgres.StageSession},
		}
		// Register all stages even before the database is available. The SQL handler
		// answers with the reason when it cannot, so a missing DSN produces an
		// explained refusal rather than a stage that is declared and absent.
		// Trimming the list here instead would make this process disagree with
		// process-contracts.json exactly when the database is unreachable.
		sqlHandler := postgres.NewSQLHandler()
		sessionHandler := postgres.NewSessionHandler(ctx)
		config.Handler = func(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
			if invocation.StageID == postgres.StageSession {
				return sessionHandler(invocation, frame)
			}
			if invocation.StageID == postgres.StageSQL {
				return sqlHandler(invocation, frame)
			}
			return postgres.Handle(invocation, frame)
		}
	// "aimee" is what a deployment installs this as: the id in
	// process-contracts.json and the executable every generated grant pins.
	//
	// "db1" and "store" stay accepted rather than being cleaned away. A grant
	// generated before the rename pins the old name, and an installed deployment
	// does not regenerate its grants because this tree moved a directory -- so
	// dropping them turns an upgrade into a module that cannot attach, which
	// presents as the store being absent rather than as a name that changed.
	case "aimee", "store", "db1":
		config.ModuleName = name
		config.PrincipalRef = aimee.PrincipalRef
		announcer := aimeeprocess.NewAnnouncer()
		module, err := aimeeprocess.New(ctx, moduleBusSocket, announcer)
		if err != nil {
			return config, false
		}
		config.Stages = module.Stages()
		config.Handler = module.Handle
		config.Started = func(publisher ring.Publisher) { announcer.Start(ctx, publisher) }
	default:
		return ring.ModuleProcessConfig{}, false
	}
	return config, true
}

func moduleConfigRuntime(ctx context.Context, executable, moduleBusSocket string) (ring.ModuleProcessConfig, bool) {
	name := strings.TrimPrefix(filepath.Base(executable), "aimee-module-")
	config := ring.ModuleProcessConfig{PrincipalClass: 1}

	// Plugin modules are instanced: `aimee-module-mcp-github` hosts exactly one
	// MCP server under the group "github". They are matched by prefix because
	// the set is a deployment decision, not a compile-time list -- a fleet may
	// run ten of them, each its own process and its own failure domain.
	if instance, isPlugin := strings.CutPrefix(name, "mcp-"); isPlugin {
		return mcpModuleConfig(ctx, config, moduleBusSocket, name, instance)
	}
	if cfg, ok := staticModuleConfig(name, config); ok {
		return cfg, true
	}
	return statefulModuleConfig(ctx, name, moduleBusSocket, config)
}

func run(ctx context.Context, args []string) error {
	if len(args) != 2 {
		return errUsage
	}
	if filepath.Base(args[0]) == "aimee-module-memory" {
		return memoryadapter.Unavailable()
	}
	config, ok := moduleConfigRuntime(ctx, args[0], args[1])
	if !ok {
		// A recognised module that could not start sets its name before giving
		// up, and has already logged why. Reporting that as an unknown
		// executable sends the reader to check the binary's name when the real
		// answer -- a missing DSN, an unreachable database -- is the line above.
		if config.ModuleName != "" {
			return fmt.Errorf("module %q could not start; see the error above",
				config.ModuleName)
		}
		return fmt.Errorf("unknown Go module executable %q", filepath.Base(args[0]))
	}
	if config.ModuleName == "postgres" {
		if socket := os.Getenv("AIMEE_POSTGRES_STORAGE_SOCKET"); socket != "" {
			go storage.MaintainUnlock(ctx, socket, os.Getenv("AIMEE_HOME"))
		}
		defer postgres.Close()
	}
	if config.ModuleName == "egress" {
		ownerContext, stopOwner := context.WithCancel(ctx)
		defer stopOwner()
		handler, closeVault, vaultDone, err := egress.PrepareHandler(ownerContext)
		if err != nil {
			return err
		}
		defer closeVault()
		config.Handler = handler
		go func() {
			select {
			case <-vaultDone:
				stopOwner()
			case <-ownerContext.Done():
			}
		}()
		ctx = ownerContext
		/* The bus host authenticates /proc/<pid>/exe during attach. Becoming
		 * non-dumpable first makes that identity check fail even for the same
		 * uid. The runtime invokes this hook immediately after authenticated
		 * attach and before it accepts a request. */
		config.AfterAttach = hardenEgressCredentialOwner
	}
	if config.ModuleName != "egress" && config.ModuleName != "postgres" &&
		config.ModuleName != "sandbox" {
		if err := installModuleNetworkGuard(); err != nil {
			return fmt.Errorf("module %q cannot remove ambient network privilege: %w",
				config.ModuleName, err)
		}
	}
	config.SocketPath = args[1]
	return ring.RunModuleProcess(ctx, config)
}

func parseModuleGOGC(raw string) (int, bool) {
	v := strings.TrimSpace(raw)
	if v == "" || strings.EqualFold(v, "inherit") {
		return 0, false
	}
	if strings.EqualFold(v, "off") {
		return -1, true
	}
	n, err := strconv.Atoi(v)
	if err != nil || n < 0 {
		return 0, false
	}
	return n, true
}

func parseModuleMemLimit(raw string) (int64, bool) {
	v := strings.TrimSpace(raw)
	if v == "" || strings.EqualFold(v, "inherit") {
		return 0, false
	}
	if strings.EqualFold(v, "off") {
		return math.MaxInt64, true
	}
	mult := int64(1)
	lower := strings.ToLower(v)
	switch {
	case strings.HasSuffix(lower, "gib"):
		mult = 1 << 30
		v = strings.TrimSpace(v[:len(v)-3])
	case strings.HasSuffix(lower, "mib"):
		mult = 1 << 20
		v = strings.TrimSpace(v[:len(v)-3])
	case strings.HasSuffix(lower, "kib"):
		mult = 1 << 10
		v = strings.TrimSpace(v[:len(v)-3])
	case strings.HasSuffix(lower, "b"):
		v = strings.TrimSpace(v[:len(v)-1])
	}
	n, err := strconv.ParseInt(v, 10, 64)
	if err != nil || n <= 0 || n > math.MaxInt64/mult {
		return 0, false
	}
	return n * mult, true
}

func resolveModuleGCTuning(modName, profile, modGOGC, hostGOGC, modMem, hostMem string) (maxProcs int, gogc int, setGOGC bool, memLimit int64, setMemLimit bool) {
	maxProcs = 2
	defaultMem := int64(32 << 20)
	switch modName {
	case "postgres", "aimee", "store", "db1":
		maxProcs = 8
		defaultMem = 128 << 20
	case "providers", "delegates", "egress", "workflows", "server", "kb":
		maxProcs = 4
		defaultMem = 64 << 20
	}
	embeddedProfile := strings.EqualFold(strings.TrimSpace(profile), "embedded")

	modGOGC = strings.TrimSpace(modGOGC)
	if n, ok := parseModuleGOGC(modGOGC); ok {
		gogc, setGOGC = n, true
	} else if modGOGC == "" && (embeddedProfile || strings.TrimSpace(hostGOGC) == "") {
		gogc, setGOGC = 50, true
	}

	modMem = strings.TrimSpace(modMem)
	if lim, ok := parseModuleMemLimit(modMem); ok {
		memLimit, setMemLimit = lim, true
	} else if modMem == "" && (embeddedProfile || strings.TrimSpace(hostMem) == "") {
		memLimit, setMemLimit = defaultMem, true
	}
	return maxProcs, gogc, setGOGC, memLimit, setMemLimit
}

func main() {
	// Tune scheduler width, GC aggressiveness, and soft memory ceiling per
	// module tier unless operator env overrides them. With ~18–24 isolated Go
	// module processes sharing a host, default GOGC=100 and unbounded heaps
	// waste hundreds of MiB across lightweight pure-IPC modules.
	modName := strings.TrimPrefix(filepath.Base(os.Args[0]), "aimee-module-")
	maxProcs, gogc, setGOGC, memLimit, setMemLimit := resolveModuleGCTuning(
		modName,
		os.Getenv("AIMEE_DEPLOYMENT_PROFILE"),
		os.Getenv("AIMEE_MODULE_GOGC"),
		os.Getenv("GOGC"),
		os.Getenv("AIMEE_MODULE_GOMEMLIMIT"),
		os.Getenv("GOMEMLIMIT"),
	)
	if os.Getenv("GOMAXPROCS") == "" {
		if n := runtime.NumCPU(); n > maxProcs {
			runtime.GOMAXPROCS(maxProcs)
		}
	}
	if setGOGC {
		debug.SetGCPercent(gogc)
	}
	if setMemLimit {
		debug.SetMemoryLimit(memLimit)
	}
	if handled, code := providers.ModelServicesBootstrap(os.Args); handled {
		os.Exit(code)
	}
	if handled, code := identity.Bootstrap(os.Args); handled {
		os.Exit(code)
	}
	if handled, code := storage.Bootstrap(os.Args); handled {
		os.Exit(code)
	}
	if handled, code := providers.RunBootstrapLookup(os.Args); handled {
		os.Exit(code)
	}
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	if len(os.Args) == 2 && os.Args[1] == "__aimee_postgres_local_session" {
		if err := postgres.ServeLocalSession(ctx, os.Stdin, os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, "PostgreSQL local session failed")
			os.Exit(1)
		}
		return
	}
	if len(os.Args) >= 3 && (os.Args[1] == "--re-local" || (os.Args[1] == "--local" && (strings.Contains(filepath.Base(os.Args[0]), "reverse-engineering") || filepath.Base(os.Args[0]) == "aimee-re"))) {
		rawArgs, rerr := io.ReadAll(io.LimitReader(os.Stdin, 16*1024*1024))
		if rerr != nil {
			fmt.Fprintf(os.Stderr, "aimee-re: failed to read stdin: %v\n", rerr)
			os.Exit(1)
		}
		out, lerr := reverseengineering.RunLocal(ctx, os.Args[2], json.RawMessage(rawArgs), "")
		if lerr != nil {
			fmt.Fprintf(os.Stderr, "aimee-re: %v\n", lerr)
			os.Exit(1)
		}
		_, _ = os.Stdout.Write(out)
		_, _ = os.Stdout.Write([]byte{'\n'})
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "__aimee_supervise_modules" {
		if len(os.Args) != 5 {
			fmt.Fprintln(os.Stderr, "invalid role composition arguments")
			os.Exit(2)
		}
		var err error
		switch filepath.Base(os.Args[0]) {
		case "aimee-module-server":
			err = serverrole.Supervise(ctx, os.Args[2], os.Args[3], os.Args[4])
		case "aimee-module-kb":
			err = kbrole.Supervise(ctx, os.Args[2], os.Args[3], os.Args[4])
		default:
			err = errors.New("composition requires an installed Server or KB module")
		}
		if err != nil {
			fmt.Fprintf(os.Stderr, "aimee composition: %v\n", err)
			os.Exit(1)
		}
		return
	}
	// The ring's telemetry exporter (D16): a supervised process of its own,
	// granted the host's telemetry ring, serving no stage.
	if filepath.Base(os.Args[0]) == "aimee-module-ring-telemetry" {
		if len(os.Args) != 2 {
			fmt.Fprintln(os.Stderr, "usage: aimee-module-ring-telemetry <module-bus-socket>")
			os.Exit(2)
		}
		if err := observability.RunRingTelemetry(ctx, os.Args[1], ""); err != nil {
			fmt.Fprintf(os.Stderr, "aimee-module-ring-telemetry: %v\n", err)
			os.Exit(1)
		}
		return
	}
	if err := run(ctx, os.Args); err != nil {
		fmt.Fprintf(os.Stderr, "aimee-module: %v\n", err)
		os.Exit(1)
	}
}
