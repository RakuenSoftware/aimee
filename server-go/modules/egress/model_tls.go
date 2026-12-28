package egress

import (
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"sync"
)

type cachedModelTLS struct {
	sig string
	cfg *tls.Config
}

var (
	modelTLSMu            sync.RWMutex
	modelTLSCache         = map[string]cachedModelTLS{}
	egressTLSSessionCache = tls.NewLRUClientSessionCache(64)
)

func modelTLSSignature(dir string) (string, error) {
	names := [3]string{"ca.pem", "client.pem", "client.key"}
	var sig [3]string
	for i, name := range names {
		info, err := os.Stat(filepath.Join(dir, name))
		if err != nil {
			return "", err
		}
		sig[i] = fmt.Sprintf("%d:%d", info.ModTime().UnixNano(), info.Size())
	}
	return sig[0] + "|" + sig[1] + "|" + sig[2], nil
}

// Select a local identity from the authorized purpose and exact service origin.
// Callers cannot supply key paths, trust roots or a profile override. Redirects
// are not followed by executeHTTP, so the client identity cannot escape this hop.
func modelTLSConfig(target *url.URL, purpose, root string) (*tls.Config, error) {
	cfg, _, err := modelTLSConfigWithSig(target, purpose, root)
	return cfg, err
}

func modelTLSConfigWithSig(target *url.URL, purpose, root string) (*tls.Config, string, error) {
	config := &tls.Config{
		MinVersion: tls.VersionTLS12,
		ServerName: target.Hostname(),
	}
	profile := ""
	switch target.Hostname() {
	case "aimee-embedder":
		if target.Scheme != "https" || target.Host != "aimee-embedder:8762" || (purpose != "embedding" && purpose != "embedding-health") {
			return nil, "", errors.New("invalid local embedding origin or purpose")
		}
		profile = "embedding"
	case "aimee-llm":
		if target.Scheme != "https" || target.Host != "aimee-llm:8761" || purpose != "provider" {
			return nil, "", errors.New("invalid local synthesis origin or purpose")
		}
		profile = "synthesis"
	default:
		// Only non-mTLS external targets share a TLS session cache; mTLS configs
		// must never resume a session ticket across identity changes.
		config.ClientSessionCache = egressTLSSessionCache
		return config, "default", nil
	}
	dir := filepath.Join(root, profile, "client")
	cacheKey := dir + "|" + target.Hostname()
	sig, sigErr := modelTLSSignature(dir)
	if sigErr == nil {
		modelTLSMu.RLock()
		cached, ok := modelTLSCache[cacheKey]
		modelTLSMu.RUnlock()
		if ok && cached.sig == sig {
			return cached.cfg.Clone(), profile + "|" + sig, nil
		}
	}
	ca, err := os.ReadFile(filepath.Join(dir, "ca.pem"))
	if err != nil {
		return nil, "", errors.New("local model CA is unavailable")
	}
	config.RootCAs = x509.NewCertPool()
	if !config.RootCAs.AppendCertsFromPEM(ca) {
		return nil, "", errors.New("invalid local model CA")
	}
	cert, err := tls.LoadX509KeyPair(filepath.Join(dir, "client.pem"), filepath.Join(dir, "client.key"))
	if err != nil {
		return nil, "", errors.New("local model client identity is unavailable")
	}
	config.Certificates = []tls.Certificate{cert}
	if sigErr == nil {
		modelTLSMu.Lock()
		modelTLSCache[cacheKey] = cachedModelTLS{sig: sig, cfg: config}
		modelTLSMu.Unlock()
		return config.Clone(), profile + "|" + sig, nil
	}
	return config.Clone(), "", nil
}
