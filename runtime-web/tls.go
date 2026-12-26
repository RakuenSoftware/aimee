package main

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"net"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/runtime-web/webcommon"
)

func ensureTLSCertificate(cfg *config, vault webchatVaultStore) (tls.Certificate, error) {
	if cfg.keyFile != "" {
		return tls.Certificate{}, errors.New("TLS private-key files are unsupported; import the key into Vault")
	}
	certPath := cfg.certFile
	if certPath == "" {
		certPath = filepath.Join(filepath.Dir(cfg.dbPath), "webchat.crt")
	}

	snap, err := vault.Snapshot()
	if err != nil {
		return tls.Certificate{}, err
	}
	keyPEM := []byte(snap.TLSKey)
	if len(keyPEM) == 0 {
		priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		if err != nil {
			return tls.Certificate{}, err
		}
		der, err := x509.MarshalECPrivateKey(priv)
		if err != nil {
			return tls.Certificate{}, err
		}
		keyPEM = pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: der})
		if err := vault.Seal("tls_key", keyPEM); err != nil {
			wipeBytes(keyPEM)
			return tls.Certificate{}, err
		}
	}
	defer wipeBytes(keyPEM)
	signer, err := parseTLSPrivateKey(keyPEM)
	if err != nil {
		return tls.Certificate{}, err
	}

	certPEM, readErr := os.ReadFile(certPath)
	if readErr == nil {
		if pair, err := tls.X509KeyPair(certPEM, keyPEM); err == nil && certificateCoversCurrentSANs(certPEM) {
			return pair, nil
		}
	}
	certPEM, err = generateSelfSignedCert(signer)
	if err != nil {
		return tls.Certificate{}, err
	}
	if err := os.MkdirAll(filepath.Dir(certPath), 0o700); err != nil {
		return tls.Certificate{}, err
	}
	if err := os.WriteFile(certPath, certPEM, 0o644); err != nil {
		return tls.Certificate{}, err
	}
	return tls.X509KeyPair(certPEM, keyPEM)
}

// certificateCoversCurrentSANs detects certificates minted by older runtime-web
// builds (typically DNS:localhost only). The private key remains sealed in Vault;
// only the public self-signed certificate is regenerated when the address set no
// longer covers how this instance can be reached.
func certificateCoversCurrentSANs(certPEM []byte) bool {
	block, _ := pem.Decode(certPEM)
	if block == nil || block.Type != "CERTIFICATE" {
		return false
	}
	cert, err := x509.ParseCertificate(block.Bytes)
	if err != nil || time.Now().Before(cert.NotBefore) || time.Now().After(cert.NotAfter) {
		return false
	}
	dnsNames, ipAddrs := requiredCertSANs()
	for _, name := range dnsNames {
		if cert.VerifyHostname(name) != nil {
			return false
		}
	}
	for _, ip := range ipAddrs {
		if cert.VerifyHostname(ip.String()) != nil {
			return false
		}
	}
	return true
}

func wipeBytes(value []byte) {
	webcommon.ZeroBytes(value)
}

func parseTLSPrivateKey(keyPEM []byte) (crypto.Signer, error) {
	block, _ := pem.Decode(keyPEM)
	if block == nil {
		return nil, errors.New("invalid Vault TLS private key")
	}
	if key, err := x509.ParseECPrivateKey(block.Bytes); err == nil {
		return key, nil
	}
	if key, err := x509.ParsePKCS8PrivateKey(block.Bytes); err == nil {
		if signer, ok := key.(crypto.Signer); ok {
			return signer, nil
		}
	}
	if key, err := x509.ParsePKCS1PrivateKey(block.Bytes); err == nil {
		return key, nil
	}
	return nil, errors.New("unsupported Vault TLS private key")
}

// certSANs builds the Subject Alternative Names for the auto-generated cert so
// it can actually be trusted for how the browser reaches webchat. A cert with
// only DNS:localhost cannot validate for https://<LAN-IP>:8443, which (besides
// the usual warning) makes browsers refuse to register VSCode's service worker
// ("An SSL certificate error occurred when fetching the script") so the editor's
// webviews break. Newly issued certificates retain automatic hostname and
// interface coverage alongside the declared deployment SANs. Certificate reuse
// requires only stable declared identities when configured, so a changing
// container address cannot invalidate an already trusted certificate.
// AIMEE_TLS_EXTRA_SAN is the public deployment setting and
// accepts the same comma/space-separated DNS:/IP: syntax as the native server.
func certSANs() (dnsNames []string, ipAddrs []net.IP) {
	return certSANsWithDiscovery(true)
}

func requiredCertSANs() (dnsNames []string, ipAddrs []net.IP) {
	return certSANsWithDiscovery(false)
}

func certSANsWithDiscovery(includeDiscovered bool) (dnsNames []string, ipAddrs []net.IP) {
	dnsSeen := map[string]bool{}
	ipSeen := map[string]bool{}
	addDNS := func(n string) {
		n = strings.TrimSpace(n)
		if n != "" && !dnsSeen[n] {
			dnsSeen[n] = true
			dnsNames = append(dnsNames, n)
		}
	}
	addIP := func(ip net.IP) {
		if ip != nil && !ipSeen[ip.String()] {
			ipSeen[ip.String()] = true
			ipAddrs = append(ipAddrs, ip)
		}
	}

	addDNS("localhost")
	addIP(net.ParseIP("127.0.0.1"))
	addIP(net.ParseIP("::1"))
	// Operator overrides for names/IPs not derivable here (e.g. a reverse-proxy
	// hostname). Keep the webchat-specific variable for compatibility, but honor
	// the shared deployment setting used by Compose and SmoothNAS first.
	configured := false
	for _, envName := range []string{"AIMEE_TLS_EXTRA_SAN", "AIMEE_WEBCHAT_TLS_SANS"} {
		for _, s := range strings.FieldsFunc(os.Getenv(envName), func(r rune) bool {
			return r == ',' || r == ' ' || r == '\t' || r == '\n' || r == '\r'
		}) {
			s = strings.TrimSpace(s)
			if len(s) >= 4 && strings.EqualFold(s[:4], "DNS:") {
				s = s[4:]
			} else if len(s) >= 3 && strings.EqualFold(s[:3], "IP:") {
				s = s[3:]
			}
			if s == "" {
				continue
			}
			configured = true
			if ip := net.ParseIP(s); ip != nil {
				addIP(ip)
			} else {
				addDNS(s)
			}
		}
	}
	// Preserve automatic coverage when minting a cert. During reuse, declared
	// stable identities suffice; without declarations retain legacy discovery.
	if includeDiscovered || !configured {
		if h, err := os.Hostname(); err == nil {
			addDNS(h)
		}
		if addrs, err := net.InterfaceAddrs(); err == nil {
			for _, a := range addrs {
				if ipnet, ok := a.(*net.IPNet); ok && !ipnet.IP.IsLoopback() {
					addIP(ipnet.IP)
				}
			}
		}
	}
	return dnsNames, ipAddrs
}

func generateSelfSignedCert(priv crypto.Signer) ([]byte, error) {
	dnsNames, ipAddrs := certSANs()
	now := time.Now()
	return webcommon.GenerateSelfSignedCertPEM(priv, webcommon.SelfSignedCertOptions{
		CommonName:  "aimee-runtime-web",
		DNSNames:    dnsNames,
		IPAddresses: ipAddrs,
		NotBefore:   now.Add(-time.Minute),
		NotAfter:    now.Add(10 * 365 * 24 * time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature | x509.KeyUsageCertSign,
		IsCA:        true,
	})
}
