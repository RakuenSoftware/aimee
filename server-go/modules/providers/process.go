package providers

import (
	"context"
	"errors"
	"os"
	"time"

	configclient "github.com/RakuenSoftware/aimee/server-go/config"
	"github.com/RakuenSoftware/aimee/server-go/modules/egress"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/busclient"
	"github.com/RakuenSoftware/aimee/server-go/modules/providers/vaultresource"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func NewDefaultHandler() (ring.ModuleHandler, error) {
	if len(os.Args) != 2 {
		return nil, errors.New("module bus socket required")
	}
	return NewProcessHandler(context.Background(), os.Args[1], os.Getenv("AIMEE_HOME"))
}

func NewProcessHandler(ctx context.Context, socket, home string) (ring.ModuleHandler, error) {
	store, err := NewStore(home)
	if err != nil {
		return nil, err
	}
	if socket == "" {
		return NewManager(store, nil).Handle, nil
	}
	caller, cleanup, err := busclient.Connect(ctx, socket, 1, egress.ProvidersClientRef)
	if err != nil {
		return nil, err
	}
	transport, err := egress.NewBusAuthorizer(caller)
	if err != nil {
		cleanup()
		return nil, err
	}
	config, err := configclient.NewClient(caller, 5*time.Second)
	if err != nil {
		cleanup()
		return nil, err
	}
	context.AfterFunc(ctx, cleanup)
	manager := NewManager(store, vaultresource.VaultResources{Home: home})
	manager.SetEgress(transport)
	manager.SetConfig(config)
	return manager.Handle, nil
}
