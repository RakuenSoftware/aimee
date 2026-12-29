package egress

import (
	"context"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"strings"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	credentialVersion          = 1
	credentialHandleForge      = "forge"
	credentialHostForge        = "api.github.com"
	credentialMaxLifetime      = 60 * time.Second
	mergeCredentialMaxLifetime = 180 * time.Second
	credentialKeyIDBytes       = 16
	credentialPublicBytes      = 32
	credentialNonceBytes       = 12
	credentialTagBytes         = 16
	credentialMaxPlaintext     = 4096
)

var (
	credentialKDFDomain = []byte("aimee.egress.x25519.v1\x00")
	credentialAADDomain = []byte("aimee.egress.credential.v1\x00")
)

// CredentialEnvelope is safe to relay through a caller process: it contains a
// short-lived ciphertext bound to one egress identity, caller, forge operation,
// host and repository. It never contains a reusable bearer in plaintext.
type CredentialEnvelope struct {
	Version            int    `json:"version"`
	KeyID              string `json:"key_id"`
	EphemeralPublicKey string `json:"ephemeral_public_key"`
	Nonce              string `json:"nonce"`
	Ciphertext         string `json:"ciphertext"`
	ExpiresAt          int64  `json:"expires_at"`
	Handle             string `json:"handle"`
	Host               string `json:"host"`
	Operation          string `json:"operation"`
	Resource           string `json:"resource"`
	PrincipalRef       uint32 `json:"principal_ref"`
}

type credentialBroker struct {
	private *ecdh.PrivateKey
	keyID   string
}

func newCredentialBroker() (*credentialBroker, error) {
	private, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		return nil, fmt.Errorf("egress credential key generation: %w", err)
	}
	id := make([]byte, credentialKeyIDBytes)
	if _, err := rand.Read(id); err != nil {
		return nil, fmt.Errorf("egress credential key id generation: %w", err)
	}
	return &credentialBroker{private: private, keyID: hex.EncodeToString(id)}, nil
}

func (b *credentialBroker) publicReply() ([]byte, ring.ModuleStatus) {
	if b == nil || b.private == nil || len(b.keyID) != credentialKeyIDBytes*2 {
		return nil, ring.ModuleStatusInternal
	}
	reply, err := json.Marshal(struct {
		Version   int    `json:"version"`
		KeyID     string `json:"key_id"`
		PublicKey string `json:"public_key"`
	}{credentialVersion, b.keyID, base64.StdEncoding.EncodeToString(b.private.PublicKey().Bytes())})
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return reply, ring.ModuleStatusOK
}

func credentialAAD(envelope CredentialEnvelope) ([]byte, error) {
	forge := envelope.Handle == credentialHandleForge && envelope.Host == credentialHostForge && envelope.PrincipalRef == GitClientRef && forgeOperation(envelope.Operation) && forgeResource(envelope.Resource)
	provider := envelope.Handle == "provider" && (envelope.PrincipalRef == ProvidersClientRef || envelope.PrincipalRef == DelegatesClientRef) && envelope.Host != "" && envelope.Resource != "" && len(envelope.Resource) < 64 && (envelope.Operation == "bearer" || envelope.Operation == "x-api-key")
	if envelope.Version != credentialVersion || (!forge && !provider) || envelope.ExpiresAt <= 0 {
		return nil, errors.New("invalid credential scope")
	}
	fields := []string{envelope.Handle, envelope.Host, envelope.Operation, envelope.Resource}
	length := len(credentialAADDomain) + 4 + 8
	for _, field := range fields {
		if strings.IndexByte(field, 0) >= 0 {
			return nil, errors.New("invalid credential scope")
		}
		length += len(field) + 1
	}
	aad := make([]byte, 0, length)
	aad = append(aad, credentialAADDomain...)
	for _, field := range fields {
		aad = append(aad, field...)
		aad = append(aad, 0)
	}
	var numeric [12]byte
	binary.BigEndian.PutUint32(numeric[:4], envelope.PrincipalRef)
	binary.BigEndian.PutUint64(numeric[4:], uint64(envelope.ExpiresAt))
	aad = append(aad, numeric[:]...)
	return aad, nil
}

func (b *credentialBroker) decrypt(now time.Time, invocation ring.ModuleInvocation,
	request HTTPRequest, targetHost string) ([]byte, error) {
	if b == nil || b.private == nil || request.Credential == nil ||
		(request.CredentialHandle != credentialHandleForge && request.CredentialHandle != "provider") || request.CredentialScope == "" ||
		request.CredentialResource == "" {
		return nil, errors.New("credential handle is unavailable")
	}
	envelope := *request.Credential
	if invocation.PrincipalRef != envelope.PrincipalRef || request.CredentialHandle != envelope.Handle ||
		request.CredentialScope != envelope.Operation || request.CredentialResource != envelope.Resource ||
		!strings.EqualFold(targetHost, envelope.Host) || envelope.KeyID != b.keyID {
		return nil, errors.New("credential scope mismatch")
	}
	maxLifetime := credentialMaxLifetime
	if envelope.Handle == credentialHandleForge && envelope.Operation == "pr_merge" {
		maxLifetime = mergeCredentialMaxLifetime
	}
	expires := time.Unix(envelope.ExpiresAt, 0)
	if !now.Before(expires) || expires.Sub(now) > maxLifetime {
		return nil, errors.New("credential envelope is expired")
	}
	peerBytes, err := base64.StdEncoding.Strict().DecodeString(envelope.EphemeralPublicKey)
	if err != nil || len(peerBytes) != credentialPublicBytes {
		return nil, errors.New("invalid credential public key")
	}
	nonce, err := base64.StdEncoding.Strict().DecodeString(envelope.Nonce)
	if err != nil || len(nonce) != credentialNonceBytes {
		return nil, errors.New("invalid credential nonce")
	}
	ciphertext, err := base64.StdEncoding.Strict().DecodeString(envelope.Ciphertext)
	if err != nil || len(ciphertext) <= credentialTagBytes || len(ciphertext) > credentialMaxPlaintext+credentialTagBytes {
		return nil, errors.New("invalid credential ciphertext")
	}
	peer, err := ecdh.X25519().NewPublicKey(peerBytes)
	if err != nil {
		return nil, errors.New("invalid credential public key")
	}
	shared, err := b.private.ECDH(peer)
	if err != nil {
		return nil, errors.New("credential key agreement failed")
	}
	keyInput := make([]byte, 0, len(credentialKDFDomain)+len(shared)+credentialPublicBytes*2)
	keyInput = append(keyInput, credentialKDFDomain...)
	keyInput = append(keyInput, shared...)
	keyInput = append(keyInput, peerBytes...)
	keyInput = append(keyInput, b.private.PublicKey().Bytes()...)
	key := sha256.Sum256(keyInput)
	clear(shared)
	clear(keyInput)
	block, err := aes.NewCipher(key[:])
	clear(key[:])
	if err != nil {
		return nil, errors.New("credential cipher setup failed")
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, errors.New("credential cipher setup failed")
	}
	aad, err := credentialAAD(envelope)
	if err != nil {
		return nil, err
	}
	plaintext, err := gcm.Open(nil, nonce, ciphertext, aad)
	if err != nil || len(plaintext) == 0 || len(plaintext) > credentialMaxPlaintext {
		clear(plaintext)
		return nil, errors.New("credential authentication failed")
	}
	return plaintext, nil
}

func forgeOperation(operation string) bool {
	switch operation {
	case "default_branch", "pr_create", "pr_find_open", "pr_list_open", "pr_info", "pr_edit", "pr_merge":
		return true
	default:
		return false
	}
}

func forgeResource(resource string) bool {
	parts := strings.Split(resource, "/")
	return len(parts) == 2 && validForgeName(parts[0]) && validForgeName(parts[1])
}

func validForgeName(name string) bool {
	if name == "" || len(name) > 100 {
		return false
	}
	for index := range len(name) {
		char := name[index]
		if !(char >= 'a' && char <= 'z' || char >= 'A' && char <= 'Z' || char >= '0' && char <= '9' ||
			char == '-' || char == '_' || char == '.') {
			return false
		}
	}
	return true
}

// SealProviderCredential binds one provider key to the egress process, caller,
// destination origin, account and authentication scheme. Only ciphertext crosses
// the module transport to the network owner.
func (a *BusAuthorizer) SealProviderCredential(ctx context.Context, trace uint64, target, account, auth string, secret []byte) (*CredentialEnvelope, error) {
	return a.SealProviderCredentialForPrincipal(ctx, trace, ProvidersClientRef, target, account, auth, secret)
}

func (a *BusAuthorizer) SealProviderCredentialForPrincipal(ctx context.Context, trace uint64, principalRef uint32, target, account, auth string, secret []byte) (*CredentialEnvelope, error) {
	raw, err := a.caller.Call(ctx, EventCredentialKey, StageCredentialKey, trace, 5*time.Second, nil)
	if err != nil {
		return nil, err
	}
	var key struct {
		Version   int    `json:"version"`
		KeyID     string `json:"key_id"`
		PublicKey string `json:"public_key"`
	}
	if json.Unmarshal(raw, &key) != nil || key.Version != credentialVersion {
		return nil, errors.New("invalid egress credential key")
	}
	pub, err := base64.StdEncoding.Strict().DecodeString(key.PublicKey)
	if err != nil {
		return nil, err
	}
	receiver, err := ecdh.X25519().NewPublicKey(pub)
	if err != nil {
		return nil, err
	}
	sender, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		return nil, err
	}
	shared, err := sender.ECDH(receiver)
	if err != nil {
		return nil, err
	}
	defer clear(shared)
	input := append([]byte(nil), credentialKDFDomain...)
	input = append(input, shared...)
	input = append(input, sender.PublicKey().Bytes()...)
	input = append(input, pub...)
	derived := sha256.Sum256(input)
	clear(input)
	defer clear(derived[:])
	block, err := aes.NewCipher(derived[:])
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	nonce := make([]byte, gcm.NonceSize())
	if _, err = rand.Read(nonce); err != nil {
		return nil, err
	}
	destination, err := url.Parse(target)
	if err != nil {
		return nil, err
	}
	envelope := CredentialEnvelope{Version: credentialVersion, KeyID: key.KeyID, ExpiresAt: time.Now().Add(30 * time.Second).Unix(), Handle: "provider", Host: destination.Scheme + "://" + destination.Host, Operation: auth, Resource: account, PrincipalRef: principalRef}
	aad, err := credentialAAD(envelope)
	if err != nil {
		return nil, err
	}
	envelope.EphemeralPublicKey = base64.StdEncoding.EncodeToString(sender.PublicKey().Bytes())
	envelope.Nonce = base64.StdEncoding.EncodeToString(nonce)
	envelope.Ciphertext = base64.StdEncoding.EncodeToString(gcm.Seal(nil, nonce, secret, aad))
	return &envelope, nil
}
