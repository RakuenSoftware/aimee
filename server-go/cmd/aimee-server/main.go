package main

import (
	"context"
	"flag"
	"fmt"
	"log"
	"log/slog"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"sync"
	"syscall"
	"time"

	aimeecontract "github.com/RakuenSoftware/aimee/server-go/aimee"
	appconfig "github.com/RakuenSoftware/aimee/server-go/config"
	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/api"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/engine"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
	"github.com/RakuenSoftware/aimee/server-go/modules/observability"
	roundtablemod "github.com/RakuenSoftware/aimee/server-go/modules/roundtable"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func configuredForge(url, socket string) (engine.Forge, error) {
	if url == "" && socket == "" {
		return nil, nil
	}
	// Forge credentials remain behind the owner-only Unix resource plane. A URL
	// without its socket is invalid configuration, not a reason to silently run
	// the native workflow engine without forge support.
	forge, err := engine.NewHTTPForge(engine.HTTPForgeConfig{BaseURL: url, UnixSocket: socket})
	if err != nil {
		return nil, err
	}
	return forge, nil
}

func main() {
	homeDefault := os.Getenv("AIMEE_HOME")
	if homeDefault == "" {
		userHome, err := os.UserHomeDir()
		if err != nil {
			log.Fatal(err)
		}
		homeDefault = filepath.Join(userHome, ".config", "aimee")
	}
	home := flag.String("home", homeDefault, "aimee state directory")
	runnerURL := flag.String("runner-url", os.Getenv("AIMEE_WFE_RUNNER_URL"),
		"typed WFE runner endpoint; empty keeps execution disabled")
	runnerSocket := flag.String("runner-socket", os.Getenv("AIMEE_WFE_RUNNER_SOCKET"),
		"optional Unix socket for the typed WFE runner")
	forgeURL := flag.String("forge-service-url", os.Getenv("AIMEE_FORGE_SERVICE_URL"),
		"legacy forge resource-plane base URL")
	forgeSocket := flag.String("forge-service-socket", os.Getenv("AIMEE_FORGE_SERVICE_SOCKET"),
		"legacy forge resource-plane Unix socket")
	workflowDir := flag.String("workflow-dir", "", "workflow definition directory")
	moduleBusSocket := flag.String("module-bus-socket", os.Getenv("AIMEE_MODULE_BUS_SOCKET"),
		"daemon module bus socket; reviews are requested over it")
	metricsConfig := observability.MetricsServerConfigFromEnv("AIMEE_SERVER")
	flag.StringVar(&metricsConfig.Endpoint, "observability-listen", metricsConfig.Endpoint,
		"optional Prometheus listener: tcp://host:port or unix:///absolute/path")
	flag.StringVar(&metricsConfig.TLSCertificateFile, "observability-tls-certificate",
		metricsConfig.TLSCertificateFile, "TLS certificate chain for the Prometheus listener")
	flag.StringVar(&metricsConfig.TLSKeyFile, "observability-tls-key",
		metricsConfig.TLSKeyFile, "owner-only TLS private key for the Prometheus listener")
	flag.StringVar(&metricsConfig.TLSClientCAFile, "observability-tls-client-ca",
		metricsConfig.TLSClientCAFile, "CA bundle requiring Prometheus client certificates")
	flag.StringVar(&metricsConfig.BearerTokenFile, "observability-bearer-token-file",
		metricsConfig.BearerTokenFile, "owner-only file containing the Prometheus bearer token")
	concurrency := flag.Int("workflow-concurrency", envInt("AIMEE_AUTONOMY_CONCURRENCY", 5),
		"maximum concurrent work items across the whole WFE (total agent budget)")
	flag.Parse()
	if *workflowDir == "" {
		*workflowDir = filepath.Join(*home, "workflows")
	}
	if err := os.MkdirAll(*home, 0o700); err != nil {
		log.Fatalf("create aimee home: %v", err)
	}
	telemetry, err := observability.New(context.Background(),
		observability.ConfigFromEnv("aimee-server", os.Getenv("AIMEE_VERSION")))
	if err != nil {
		log.Fatalf("initialize observability: %v", err)
	}
	slog.SetDefault(telemetry.LocalLogger("aimee-server"))
	var metricsServer *observability.MetricsServer
	defer func() {
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if metricsServer != nil {
			if err := metricsServer.Shutdown(ctx); err != nil {
				log.Printf("shutdown observability listener: %v", err)
			}
		}
		if err := telemetry.Shutdown(ctx); err != nil {
			log.Printf("shutdown observability: %v", err)
		}
	}()

	// The store is the DB1 module now, not a file. This process used to open
	// $home/aimee.db directly -- the module's own file -- which made two
	// processes with two schema authorities on one store. It reaches the module
	// over the bus instead, which is why the attach happens here, before
	// anything that needs a store, rather than further down beside the runner.
	rootCtx, rootCancel := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer rootCancel()
	if *moduleBusSocket == "" {
		log.Fatal("the workflow engine needs --module-bus-socket " +
			"(or AIMEE_MODULE_BUS_SOCKET): DB1 is reached through the module, not a file")
	}
	// Wait rather than race the supervisor. The daemon owns the bus socket and
	// the DB1 module attaches to it on its own schedule, so a WFE that started
	// first would otherwise exit on a boot ordering it cannot control -- and a
	// crash-looping engine is a worse failure than a slow one.
	caller, closeBus, err := busclient.ConnectWithRetry(rootCtx, *moduleBusSocket,
		engine.BusPrincipalClass, engine.WFEBusPrincipalRef, 60*time.Second, 250*time.Millisecond)
	if err != nil {
		log.Fatalf("attach to the module bus: %v", err)
	}
	// Shutdown must cancel and drain background callers before unmapping their
	// shared bus region. Detaching first races scheduler/config calls already
	// inside emit and can turn an ordinary SIGTERM into a use-after-unmap SIGSEGV.
	var bgWG sync.WaitGroup
	defer func() {
		rootCancel()
		bgWG.Wait()
		closeBus()
	}()
	storeClient, err := aimeecontract.NewClient(caller, 0)
	if err != nil {
		log.Fatalf("db1 bus client: %v", err)
	}
	store, err := workflowstore.OpenBus(storeClient)
	if err != nil {
		log.Fatal(err)
	}
	defer store.Close()
	// Attached is not the same as served: the module may still be starting. Wait
	// for it to answer before anything asks it a question it would report as a
	// failure rather than as a delay.
	if err := waitForStore(rootCtx, store, 60*time.Second); err != nil {
		log.Fatalf("DB1 module did not answer: %v", err)
	}
	configClient, err := appconfig.NewClient(caller, 0)
	if err != nil {
		log.Fatalf("config bus client: %v", err)
	}
	// Read config from a cache the module's config-changed announcements keep
	// current, instead of asking the module several times a second.
	configClient.Subscribe(caller)
	if err := waitForConfig(rootCtx, configClient, 60*time.Second); err != nil {
		log.Fatalf("config module did not answer: %v", err)
	}
	artifacts, err := wfe.NewArtifactStore(filepath.Join(*home, "wfe-artifacts"))
	if err != nil {
		log.Fatal(err)
	}
	handler, err := api.New(store, artifacts, *workflowDir)
	if err != nil {
		log.Fatal(err)
	}
	handler.SetConfigStore(configClient)
	runner, worktreeManager, err := buildWorkflowRunner(caller, store, artifacts, *home, *workflowDir, *runnerURL, *runnerSocket, *forgeURL, *forgeSocket, *moduleBusSocket)
	if err != nil {
		log.Fatal(err)
	}
	if runner != nil {
		if err := startWorkflowScheduler(rootCtx, &bgWG, caller, store, configClient, artifacts, handler, runner, worktreeManager, *workflowDir, *concurrency); err != nil {
			log.Fatal(err)
		}
	}

	metricsServer, err = observability.StartMetricsServer(metricsConfig, telemetry.MetricsHandler())
	if err != nil {
		log.Fatalf("initialize observability listener: %v", err)
	}
	if metricsServer != nil {
		log.Printf("Prometheus metrics listening on %s", metricsServer.Addr())
		go func() {
			if err := <-metricsServer.Done(); err != nil {
				log.Printf("observability listener stopped: %v", err)
			}
		}()
	}

	// The authenticated module stage is the only workflow control ingress.
	// A second HTTP socket would trust caller-supplied identity headers without
	// the host's source admission. Run the stage on this lifecycle so shutdown
	// drains its handlers before the outbound store caller is detached.
	log.Printf("Go workflow control serving authenticated module bus %s", *moduleBusSocket)
	err = ring.RunModuleProcess(rootCtx, ring.ModuleProcessConfig{
		SocketPath:     *moduleBusSocket,
		ModuleName:     "workflows",
		PrincipalClass: 1,
		PrincipalRef:   20,
		Stages: []ring.ModuleStage{
			{EventKind: workflows.EventAdvance, StageID: workflows.StageAdvance},
			{EventKind: workflows.EventControl, StageID: workflows.StageControl},
			{EventKind: workflows.EventGateDecide, StageID: workflows.StageGateDecide},
			{EventKind: workflows.EventAutonomousRoute, StageID: workflows.StageAutonomousRoute},
		},
		Handler: workflows.NewHandlerContext(rootCtx, handler),
	})
	if rootCtx.Err() == nil {
		log.Printf("workflow control module stopped: %v", err)
	}
}

func buildWorkflowRunner(
	caller *ring.ConcurrentModuleCaller,
	store *workflowstore.Store,
	artifacts *wfe.ArtifactStore,
	home, workflowDir, runnerURL, runnerSocket, forgeURL, forgeSocket, moduleBusSocket string,
) (engine.Runner, *engine.WorktreeManager, error) {
	if runnerURL != "" {
		runner, err := engine.NewHTTPRunner(engine.HTTPRunnerConfig{
			Endpoint: runnerURL, UnixSocket: runnerSocket,
		})
		return runner, nil, err
	}
	// One attach, one caller: the store above already holds it, and a second
	// attach under the same principal is a second slot the bus has to reap.
	agents, err := delegatecontract.NewBusClient(caller, 0)
	if err != nil {
		return nil, nil, err
	}
	worktrees, err := engine.NewWorktreeManager(store, filepath.Join(home, "wfe-worktrees"))
	if err != nil {
		return nil, nil, err
	}
	workflowRegistry, err := wfe.NewRegistry(workflowDir)
	if err != nil {
		return nil, nil, err
	}
	forge, err := configuredForge(forgeURL, forgeSocket)
	if err != nil {
		return nil, nil, err
	}
	nativeRunner, err := engine.NewNativeRunner(store, worktrees, agents, nil, artifacts, workflowRegistry, forge)
	if err != nil {
		return nil, nil, err
	}
	// Reviews run in the roundtable module over the daemon's bus. This process
	// reuses the requesting principal already attached above; the bus admits
	// one live slot per principal. It does not host a panel, so there is one
	// implementation and one place that spends money convening seats.
	//
	// A gate whose reviewer never attached parks with that reason rather than
	// failing the run, so a bus that is not up yet delays reviews instead of
	// losing work.
	if moduleBusSocket != "" {
		reviewer, reviewerErr := engine.NewBusReviewerFromCaller(caller, 0)
		if reviewerErr != nil {
			log.Printf("roundtable reviews unavailable: %v", reviewerErr)
		} else {
			// Say so on success too. A control plane that attached and one that
			// silently did not look identical from outside until a gate hangs
			// waiting for a reply that was never routed.
			//
			// Word it as the REQUESTER attaching, which is all this proves.
			// The previous text -- "roundtable reviews over the event bus" --
			// reads as "reviews are available", and it printed identically with
			// the roundtable module disabled, because attaching as a requester
			// does not depend on anyone serving. Diagnosing a run where the
			// module was deliberately off, that line was the single strongest
			// piece of evidence that it was actually on.
			log.Printf("roundtable review requests will be sent over the event bus "+
				"(socket=%s principal=%d/%d kind=%d); a roundtable module must be "+
				"attached to answer them",
				moduleBusSocket, engine.BusPrincipalClass, engine.WFEBusPrincipalRef,
				roundtablemod.EventReview)
			nativeRunner.SetRoundtableReviewer(reviewer)
		}
	} else {
		log.Printf("roundtable reviews unavailable: no module bus socket configured")
	}
	return nativeRunner, worktrees, nil
}

func startWorkflowScheduler(
	rootCtx context.Context,
	bgWG *sync.WaitGroup,
	caller *ring.ConcurrentModuleCaller,
	store *workflowstore.Store,
	configClient *appconfig.Client,
	artifacts *wfe.ArtifactStore,
	handler *api.Server,
	runner engine.Runner,
	worktreeManager *engine.WorktreeManager,
	workflowDir string,
	concurrency int,
) error {
	workflowEngine, err := engine.New(store, artifacts, workflowDir, runner)
	if err != nil {
		return err
	}
	scheduler := engine.NewScheduler(store, workflowEngine, concurrency, nil)
	var liveMu sync.Mutex
	lastConcurrency := concurrency
	lastPolicy := engine.RunPolicy{MaxTurns: 300, MaxWall: 1800 * time.Second, AutoResumeWall: true, MaxResumes: 50}
	readInt := func(key string, fallback int) int {
		value, ok, err := configClient.IntValue(key)
		if err != nil {
			log.Printf("invalid live config %s: %v", key, err)
			return fallback
		}
		if !ok {
			return fallback
		}
		return value
	}
	scheduler.SetConcurrencySource(func() int {
		liveMu.Lock()
		defer liveMu.Unlock()
		lastConcurrency = readInt("autonomy.concurrency", lastConcurrency)
		return lastConcurrency
	})
	lastPerWorkflow := 1
	scheduler.SetPerWorkflowSource(func() int {
		liveMu.Lock()
		defer liveMu.Unlock()
		lastPerWorkflow = readInt("autonomy.per_workflow_concurrency", lastPerWorkflow)
		return lastPerWorkflow
	})
	scheduler.SetPolicySource(func() engine.RunPolicy {
		liveMu.Lock()
		defer liveMu.Unlock()
		lastPolicy.MaxTurns = readInt("autonomy.max_turns", lastPolicy.MaxTurns)
		lastPolicy.MaxWall = time.Duration(readInt("autonomy.max_wall_secs", int(lastPolicy.MaxWall/time.Second))) * time.Second
		lastPolicy.MaxResumes = readInt("autonomy.max_resumes", lastPolicy.MaxResumes)
		lastPolicy.StaleAbandon = time.Duration(readInt("autonomy.stale_abandon_secs", int(lastPolicy.StaleAbandon/time.Second))) * time.Second
		if value, ok, err := configClient.BoolValue("autonomy.auto_resume_cap_parks"); err != nil {
			log.Printf("invalid live config autonomy.auto_resume_cap_parks: %v", err)
		} else if ok {
			lastPolicy.AutoResumeWall = value
		}
		return lastPolicy
	})
	handler.SetSchedulerNotify(scheduler.Notify)
	handler.SetSchedulerCancel(scheduler.Cancel)
	// The store announces each committed lifecycle write, and a live config
	// change can open capacity: either is a reason to look, and nothing else
	// is. A missed announcement is a reason to look as well.
	caller.OnNotification(workflowstore.WorkItemChangedKind, func([]byte) { scheduler.Notify() })
	caller.OnOverflow(workflowstore.WorkItemChangedKind, scheduler.Notify)
	configClient.OnChange(scheduler.Notify)
	if worktreeManager != nil {
		handler.SetWorktreeCleanup(worktreeManager.Cleanup)
	}
	bgWG.Add(1)
	go func() {
		defer bgWG.Done()
		scheduler.Run(rootCtx)
	}()
	startTriggerWatcher(rootCtx, bgWG, configClient, handler, workflowDir)
	return nil
}

func startTriggerWatcher(
	rootCtx context.Context,
	bgWG *sync.WaitGroup,
	configClient *appconfig.Client,
	handler *api.Server,
	workflowDir string,
) {
	// Trigger definitions are live UI/config state, so a saved workflow or a
	// config change rescans at once. A defined trigger watches a git ref,
	// which nothing announces, so only then is the scan also periodic; with
	// none defined the loop sleeps until one might exist.
	triggersChanged := make(chan struct{}, 1)
	retrigger := func() {
		select {
		case triggersChanged <- struct{}{}:
		default:
		}
	}
	configClient.OnChange(retrigger)
	handler.SetTriggersChanged(retrigger)
	bgWG.Add(1)
	go func() {
		defer bgWG.Done()
		if err := wfe.WatchDefinitions(rootCtx, workflowDir, retrigger); err != nil && rootCtx.Err() == nil {
			log.Printf("workflow files edited on disk will apply on the next trigger scan: %v", err)
		}
	}()
	bgWG.Add(1)
	go func() {
		defer bgWG.Done()
		for {
			handler.ScanTriggers(rootCtx)
			var due <-chan time.Time
			var timer *time.Timer
			if handler.TriggersWatched() {
				interval := configClient.Int("trigger.scan_interval_secs", 5)
				if interval < 1 {
					interval = 1
				}
				timer = time.NewTimer(time.Duration(interval) * time.Second)
				due = timer.C
			}
			select {
			case <-rootCtx.Done():
				if timer != nil {
					timer.Stop()
				}
				return
			case <-due:
			case <-triggersChanged:
				if timer != nil {
					timer.Stop()
				}
			}
		}
	}()
}

func envInt(name string, fallback int) int {
	value := os.Getenv(name)
	if value == "" {
		return fallback
	}
	parsed, err := strconv.Atoi(value)
	if err != nil || parsed < 1 {
		return fallback
	}
	return parsed
}

func waitForReady(ctx context.Context, within time.Duration, name, target string, probe func() error) error {
	deadline := time.Now().Add(within)
	ticker := time.NewTicker(250 * time.Millisecond)
	defer ticker.Stop()
	announced := false
	for {
		if err := probe(); err == nil {
			if announced {
				log.Printf("%s is serving; workflow engine starting", name)
			}
			return nil
		} else if !announced {
			log.Printf("waiting for the %s to serve %s: %v", name, target, err)
			announced = true
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("no answer within %s", within)
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
		}
	}
}

// waitForStore blocks until the DB1 module answers a trivial read. Logged once
// when it has to wait, because a slow start and a store that never arrives look
// identical from outside until something asks.
func waitForStore(ctx context.Context, store *workflowstore.Store, within time.Duration) error {
	return waitForReady(ctx, within, "DB1 module", "the store", func() error {
		_, err := store.ActiveRootCount(ctx)
		return err
	})
}

func waitForConfig(ctx context.Context, client *appconfig.Client, within time.Duration) error {
	return waitForReady(ctx, within, "config module", "configuration", func() error {
		_, err := client.Values()
		return err
	})
}
