package api

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"os"
	"strings"
)

const maxCIEventBodyBytes = 8192

func (s *Server) SetCIWebhookSecret(secret string) {
	s.ciWebhookSecret = secret
}

func (s *Server) resolveCIWebhookSecret() string {
	if s.ciWebhookSecret != "" {
		return s.ciWebhookSecret
	}
	return os.Getenv("AIMEE_CI_WEBHOOK_SECRET")
}

func verifyCIWebhookSignature(secret, prRef, headSHA, status, sigHex string) bool {
	mac := hmac.New(sha256.New, []byte(secret))
	_, _ = mac.Write([]byte(prRef + "|" + headSHA + "|" + status))
	expected := mac.Sum(nil)
	provided, err := hex.DecodeString(strings.ToLower(strings.TrimSpace(sigHex)))
	if err != nil || len(provided) != len(expected) {
		return false
	}
	return hmac.Equal(expected, provided)
}

// devCIEvent handles POST /v1/dev/ci-event for the Go WFE: validates the HMAC
// signature, finds the matching work item by pr_ref, and immediately wakes any
// item parked in ci_pending / merge_pending when CI reaches a non-pending state
// instead of waiting out the 15-second scheduler poll backoff.
func (s *Server) devCIEvent(w http.ResponseWriter, r *http.Request) {
	secret := s.resolveCIWebhookSecret()
	if secret == "" {
		writeError(w, http.StatusServiceUnavailable, errors.New("CI webhook secret is not configured"))
		return
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, maxCIEventBodyBytes+1))
	if err != nil {
		writeError(w, http.StatusBadRequest, errors.New("failed to read request body"))
		return
	}
	if len(raw) > maxCIEventBodyBytes {
		writeError(w, http.StatusRequestEntityTooLarge, errors.New("request body exceeds 8192 bytes"))
		return
	}

	var payload struct {
		PRRef     string `json:"pr_ref"`
		HeadSHA   string `json:"head_sha"`
		Status    string `json:"status"`
		Signature string `json:"signature"`
		LogURL    string `json:"log_url"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		writeError(w, http.StatusBadRequest, errors.New("invalid JSON payload"))
		return
	}
	if payload.PRRef == "" || len(payload.PRRef) >= 256 ||
		payload.HeadSHA == "" || len(payload.HeadSHA) >= 128 ||
		payload.Signature == "" {
		writeError(w, http.StatusBadRequest, errors.New("pr_ref, head_sha, status, and signature are required"))
		return
	}
	switch payload.Status {
	case "passed", "failed", "error", "pending":
	default:
		writeError(w, http.StatusBadRequest, errors.New("status must be passed, failed, error, or pending"))
		return
	}
	if !verifyCIWebhookSignature(secret, payload.PRRef, payload.HeadSHA, payload.Status, payload.Signature) {
		writeError(w, http.StatusUnauthorized, errors.New("invalid webhook signature"))
		return
	}

	items, err := s.db.WorkItems(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, errors.New("failed to list workflow items"))
		return
	}
	var matchedID string
	var matchedPause string
	for _, item := range items {
		if item.PRRef == payload.PRRef {
			matchedID = item.ID
			matchedPause = item.PauseReason
			break
		}
	}
	if matchedID == "" {
		writeError(w, http.StatusNotFound, errors.New("no work item found for pr_ref"))
		return
	}

	woken := false
	if payload.Status != "pending" && (matchedPause == "ci_pending" || matchedPause == "merge_pending") {
		if n, err := s.db.ResumeTransient(r.Context(), matchedPause, 0); err == nil && n > 0 {
			woken = true
		}
	}
	if s.notify != nil && (woken || payload.Status != "pending") {
		s.notify()
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"ok":        true,
		"work_item": matchedID,
		"woken":     woken,
	})
}
