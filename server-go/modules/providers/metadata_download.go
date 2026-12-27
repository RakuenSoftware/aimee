package providers

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/fsx"
)

func metadataCachePath() string {
	base := os.Getenv("XDG_CACHE_HOME")
	if base == "" {
		home, _ := os.UserHomeDir()
		base = filepath.Join(home, ".cache")
	}
	return filepath.Join(base, "aimee/models_dev.json")
}
func (m *Manager) downloadMetadata(ctx context.Context) (object, error) {
	path := metadataCachePath()
	if st, err := os.Stat(path); err == nil && time.Since(st.ModTime()) >= 0 && time.Since(st.ModTime()) < 24*time.Hour {
		return object{"status": "ok", "message": "model metadata cache is fresh"}, nil
	}
	response, err := m.request(ctx, object{"endpoint": "https://models.dev", "auth_type": "none", "max_response_bytes": (16 << 20) - 12}, "GET", "/api.json", nil)
	if err != nil {
		return nil, err
	}
	if response.Status != 200 {
		return nil, errors.New("model metadata download unavailable")
	}
	entries, err := parseMetadata(response.Body)
	if err != nil || len(entries) == 0 {
		return nil, errors.New("model metadata download is invalid; existing cache retained")
	}
	if err = os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return nil, err
	}
	if err = fsx.WriteFileAtomic(path, response.Body, 0, ".models-dev-*", true); err != nil {
		return nil, err
	}
	return m.metadata.request("metadata.refresh", nil)
}
