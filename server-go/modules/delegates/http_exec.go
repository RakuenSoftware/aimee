package delegates

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"strings"
	"time"

	delegatecontract "github.com/RakuenSoftware/aimee/server-go/delegate"
	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

// HTTPTransport abstracts outbound JSON HTTP POSTs for the delegates module so
// all network I/O stays routed through the governed egress module over the bus
// (never opening direct sockets from inside aimee-module-delegates).
type HTTPTransport interface {
	PostJSON(ctx context.Context, targetURL string, headers map[string]string, body []byte, timeout time.Duration) (status int, respBody []byte, err error)
}

// AuthenticatedHTTPTransport is optionally implemented by transports backed by
// egress.BusAuthorizer so API-key-authenticated cheap models seal credentials
// without putting plaintext secrets on the bus.
type AuthenticatedHTTPTransport interface {
	HTTPTransport
	PostJSONWithCredential(ctx context.Context, targetURL, account, authMode string, secret []byte, headers map[string]string, body []byte, timeout time.Duration) (status int, respBody []byte, err error)
}

func agentHTTPURL(a agentEntry) string {
	raw := strings.TrimSpace(a.Endpoint)
	if raw == "" {
		raw = strings.TrimSpace(a.BaseURL)
	}
	if raw == "" {
		return ""
	}
	lower := strings.ToLower(raw)
	if !strings.HasPrefix(lower, "http://") && !strings.HasPrefix(lower, "https://") {
		return ""
	}
	trimmed := strings.TrimRight(raw, "/")
	if strings.HasSuffix(trimmed, "/chat/completions") {
		return trimmed
	}
	if strings.HasSuffix(trimmed, "/v1") {
		return trimmed + "/chat/completions"
	}
	return trimmed + "/v1/chat/completions"
}

func agentSupportsHTTP(a agentEntry) bool {
	return strings.TrimSpace(a.CLICmd) == "" && agentHTTPURL(a) != ""
}

type openAIChatRequest struct {
	Model    string              `json:"model"`
	Messages []openAIChatMessage `json:"messages"`
}

type openAIChatMessage struct {
	Role    string `json:"role"`
	Content string `json:"content"`
}

type openAIChatResponse struct {
	Choices []struct {
		Message struct {
			Content string `json:"content"`
		} `json:"message"`
	} `json:"choices"`
	Usage *struct {
		PromptTokens     int `json:"prompt_tokens"`
		CompletionTokens int `json:"completion_tokens"`
	} `json:"usage"`
	Error *struct {
		Message string `json:"message"`
	} `json:"error"`
}

func canonicalToOpenAIMessages(persona string, req *canonical.Request) []openAIChatMessage {
	msgs := make([]openAIChatMessage, 0, 4)
	var sysParts []string
	if p := strings.TrimSpace(persona); p != "" {
		sysParts = append(sysParts, "You are acting as "+p+".")
	}
	if req != nil {
		for _, sb := range req.System {
			if sb.Text != nil && strings.TrimSpace(*sb.Text) != "" {
				sysParts = append(sysParts, *sb.Text)
			}
		}
	}
	if len(sysParts) > 0 {
		msgs = append(msgs, openAIChatMessage{Role: "system", Content: strings.Join(sysParts, "\n\n")})
	}
	if req != nil {
		for _, m := range req.Messages {
			var parts []string
			for _, b := range m.Blocks {
				if b.Text != nil && *b.Text != "" {
					parts = append(parts, *b.Text)
				}
			}
			if len(parts) > 0 {
				msgs = append(msgs, openAIChatMessage{
					Role:    m.Role,
					Content: strings.Join(parts, "\n"),
				})
			}
		}
	}
	return msgs
}

func (r *RegistryExecutor) executeHTTP(ctx context.Context, agent agentEntry, request delegatecontract.Invocation) delegatecontract.InvocationResult {
	result := delegatecontract.InvocationResult{
		Version: delegatecontract.WireVersion,
		Status:  "failed",
		Agent:   agent.Name,
	}
	if r.httpTransport == nil {
		result.Error = "HTTP delegate transport is not configured"
		return result
	}
	if request.Tools || RoleIsWrite(request.Role) {
		result.Error = "HTTP delegate backend only supports non-tool read/review invocations"
		return result
	}
	targetURL := agentHTTPURL(agent)
	if targetURL == "" {
		result.Error = "delegate agent has no valid HTTP endpoint"
		return result
	}
	model := strings.TrimSpace(agent.Model)
	if model == "" {
		model = agent.Name
	}

	messages := canonicalToOpenAIMessages(request.Persona, request.Input)
	if len(messages) == 0 {
		result.Error = "HTTP delegate invocation has no input messages"
		return result
	}
	payload, err := json.Marshal(openAIChatRequest{Model: model, Messages: messages})
	if err != nil {
		result.Error = err.Error()
		return result
	}

	timeout := 2 * time.Minute
	if request.ExecutionTimeoutMS > 0 {
		reqTimeout := time.Duration(request.ExecutionTimeoutMS) * time.Millisecond
		if reqTimeout < timeout {
			timeout = reqTimeout
		}
	}
	headers := map[string]string{
		"content-type": "application/json",
		"accept":       "application/json",
	}
	started := time.Now()
	var status int
	var respBody []byte
	if keyEnv := strings.TrimSpace(agent.APIKeyEnv); keyEnv != "" {
		secret := strings.TrimSpace(os.Getenv(keyEnv))
		if secret == "" {
			result.Error = fmt.Sprintf("delegate credential env %s is not set", keyEnv)
			return result
		}
		authTransport, ok := r.httpTransport.(AuthenticatedHTTPTransport)
		if !ok {
			result.Error = "HTTP delegate transport does not support sealed credentials"
			return result
		}
		authMode := strings.TrimSpace(agent.AuthMode)
		if authMode == "" {
			authMode = "bearer"
		}
		status, respBody, err = authTransport.PostJSONWithCredential(ctx, targetURL, agent.Name, authMode, []byte(secret), headers, payload, timeout)
	} else {
		status, respBody, err = r.httpTransport.PostJSON(ctx, targetURL, headers, payload, timeout)
	}
	if err != nil {
		elapsed := time.Since(started)
		if errors.Is(ctx.Err(), context.DeadlineExceeded) {
			result.Error = delegatecontract.ErrDelegateExecutionDeadline.Error()
			result.Termination = &delegatecontract.TerminationDiagnostic{
				Kind:               delegatecontract.TerminationExecutionDeadline,
				ExecutionTimeoutMS: request.ExecutionTimeoutMS,
				ElapsedMS:          elapsed.Milliseconds(),
				Detail:             delegatecontract.SafeDiagnostic(err.Error()),
			}
			return result
		}
		if errors.Is(ctx.Err(), context.Canceled) {
			result.Error = context.Canceled.Error()
			result.Termination = &delegatecontract.TerminationDiagnostic{
				Kind:      delegatecontract.TerminationCancelled,
				ElapsedMS: elapsed.Milliseconds(),
				Detail:    delegatecontract.SafeDiagnostic(err.Error()),
			}
			return result
		}
		result.Error = delegatecontract.SafeDiagnostic(err.Error())
		return result
	}
	if status < 200 || status >= 300 {
		result.Error = delegatecontract.SafeDiagnostic(fmt.Sprintf("HTTP %d from %s: %s", status, agent.Name, strings.TrimSpace(string(respBody))))
		return result
	}

	var parsed openAIChatResponse
	if err := json.Unmarshal(respBody, &parsed); err != nil {
		result.Error = delegatecontract.SafeDiagnostic("decode HTTP delegate response: " + err.Error())
		return result
	}
	if parsed.Error != nil && strings.TrimSpace(parsed.Error.Message) != "" {
		result.Error = delegatecontract.SafeDiagnostic(parsed.Error.Message)
		return result
	}
	if len(parsed.Choices) == 0 || strings.TrimSpace(parsed.Choices[0].Message.Content) == "" {
		result.Error = "HTTP delegate returned empty response"
		return result
	}

	text := strings.TrimSpace(parsed.Choices[0].Message.Content)
	role := "assistant"
	resp := &canonical.Response{
		Schema: "aimee.response.v1",
		Role:   &role,
		Blocks: []canonical.ResponseBlock{{Block: canonical.Block{
			Type:    "text",
			Text:    &text,
			Context: &canonical.Context{Origin: 7, Trust: 2, Sensitivity: 1, ModelVisible: true},
		}}},
		Usage:      canonical.ZeroUsage(),
		StopReason: canonical.StopEndTurn,
	}
	if parsed.Usage != nil {
		if isLocalAgent(agent) || (agent.CostTier != nil && *agent.CostTier == 0 && agent.PriceInPerMtok == 0 && agent.PriceOutPerMtok == 0) {
			result.CostUSD = 0
			result.CostKnown = true
		} else if agent.PriceInPerMtok > 0 && agent.PriceOutPerMtok > 0 {
			result.CostUSD = (float64(parsed.Usage.PromptTokens)*agent.PriceInPerMtok +
				float64(parsed.Usage.CompletionTokens)*agent.PriceOutPerMtok) / 1e6
			result.CostKnown = true
		}
	}
	blocks := make([]canonical.Block, len(resp.Blocks))
	for i, b := range resp.Blocks {
		blocks[i] = b.Block
	}
	result.Status = "done"
	result.Output = resp
	result.History = []canonical.Message{{Role: "assistant", Blocks: blocks}}
	return result
}
