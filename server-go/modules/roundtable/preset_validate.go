package roundtable

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventPresetValidate uint32 = 9477
	StagePresetValidate uint32 = 5

	presetMaxSeats   = 32
	presetNameMax    = 64
	presetModelMax   = 128
	presetPersonaMax = 64
	presetDescMax    = 256
	presetTurnsMax   = 16
	presetDoneBarMax = 40
)

type PresetValidateRequest struct {
	Version int    `json:"version"`
	Body    string `json:"body"`
	URLName string `json:"url_name,omitempty"`
}

type ValidatedPresetSeat struct {
	Model   string `json:"model"`
	Persona string `json:"persona"`
}

type ValidatedPresetPipeline struct {
	DoneBar              string  `json:"done_bar"`
	MaxPasses            int     `json:"max_passes"`
	MaxAttemptsPerPass   int     `json:"max_attempts_per_pass"`
	MaxCostUSD           float64 `json:"max_cost_usd"`
	MaxTotalCostUSD      float64 `json:"max_total_cost_usd"`
	GateTTLH             int     `json:"gate_ttl_h"`
	ParkedReleasesSlot   bool    `json:"parked_releases_slot"`
	UnknownContextTokens int     `json:"unknown_context_tokens"`
}

type ValidatedPreset struct {
	Name              string                  `json:"name"`
	Description       string                  `json:"description"`
	Seats             []ValidatedPresetSeat   `json:"seats"`
	Chairman          string                  `json:"chairman"`
	ChairmanEnabled   bool                    `json:"chairman_enabled"`
	MinSuccessful     int                     `json:"min_successful"`
	MaxCostUSD        float64                 `json:"max_cost_usd"`
	MaxRounds         int                     `json:"max_rounds"`
	ConvergeThreshold int                     `json:"converge_threshold"`
	DeadlineMS        int                     `json:"deadline_ms"`
	Discussion        bool                    `json:"discussion"`
	Turns             string                  `json:"turns"`
	Pipeline          ValidatedPresetPipeline `json:"pipeline"`
}

type PresetValidateResponse struct {
	Valid             bool             `json:"valid"`
	ErrorCode         string           `json:"error_code,omitempty"`
	RemovedAggregator bool             `json:"removed_aggregator,omitempty"`
	Preset            *ValidatedPreset `json:"preset,omitempty"`
}

func presetNameValid(name string) bool {
	if len(name) == 0 || len(name) >= presetNameMax || name[0] == '.' {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		ok := (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
			c == '.' || c == '_' || c == '-'
		if !ok {
			return false
		}
	}
	return true
}

func truncPresetStr(s string, maxBytes int) string {
	if maxBytes <= 1 {
		return ""
	}
	if len(s) >= maxBytes {
		return s[:maxBytes-1]
	}
	return s
}

func mapStr(m map[string]any, key, dflt string) string {
	if v, ok := m[key]; ok {
		if s, ok := v.(string); ok {
			return s
		}
	}
	return dflt
}

func mapNum(m map[string]any, key string, dflt float64) float64 {
	if v, ok := m[key]; ok {
		if f, ok := v.(float64); ok {
			return f
		}
	}
	return dflt
}

func mapBool(m map[string]any, key string, dflt bool) bool {
	if v, ok := m[key]; ok {
		switch b := v.(type) {
		case bool:
			return b
		case float64:
			return b != 0.0
		}
	}
	return dflt
}

// ValidatePresetJSON validates and normalizes a roundtable preset JSON body
// with parity against roundtable_preset_from_json() in roundtable_preset.c.
func ValidatePresetJSON(body, urlName string) PresetValidateResponse {
	if body == "" {
		return PresetValidateResponse{Valid: false, ErrorCode: "invalid_json"}
	}
	var raw any
	if err := json.Unmarshal([]byte(body), &raw); err != nil {
		return PresetValidateResponse{Valid: false, ErrorCode: "invalid_json"}
	}
	root, ok := raw.(map[string]any)
	if !ok {
		return PresetValidateResponse{Valid: false, ErrorCode: "invalid_name"}
	}

	name := urlName
	if name == "" {
		name = mapStr(root, "name", "")
	}
	if !presetNameValid(name) {
		return PresetValidateResponse{Valid: false, ErrorCode: "invalid_name"}
	}

	p := ValidatedPreset{
		Name:              truncPresetStr(name, presetNameMax),
		Description:       truncPresetStr(mapStr(root, "description", ""), presetDescMax),
		Seats:             []ValidatedPresetSeat{},
		Chairman:          truncPresetStr(mapStr(root, "chairman", ""), presetModelMax),
		ChairmanEnabled:   mapBool(root, "chairman_enabled", false),
		MinSuccessful:     int(mapNum(root, "min_successful", 2)),
		MaxCostUSD:        mapNum(root, "max_cost_usd", 0.0),
		MaxRounds:         int(mapNum(root, "max_rounds", 0)),
		ConvergeThreshold: int(mapNum(root, "converge_threshold", 0)),
		DeadlineMS:        int(mapNum(root, "deadline_ms", 0)),
		Discussion:        mapBool(root, "discussion", false),
		Turns:             truncPresetStr(mapStr(root, "turns", "parallel"), presetTurnsMax),
		Pipeline: ValidatedPresetPipeline{
			MaxAttemptsPerPass: 2,
			ParkedReleasesSlot: true,
		},
	}

	if seatsRaw, ok := root["seats"].([]any); ok {
		for _, item := range seatsRaw {
			if len(p.Seats) >= presetMaxSeats {
				break
			}
			sm, ok := item.(map[string]any)
			if !ok {
				continue
			}
			model := mapStr(sm, "model", "")
			if model == "" {
				continue
			}
			p.Seats = append(p.Seats, ValidatedPresetSeat{
				Model:   truncPresetStr(model, presetModelMax),
				Persona: truncPresetStr(mapStr(sm, "persona", ""), presetPersonaMax),
			})
		}
	}

	_, removedAgg := root["aggregator"]

	if pl, ok := root["pipeline"].(map[string]any); ok {
		p.Pipeline = ValidatedPresetPipeline{
			DoneBar:              truncPresetStr(mapStr(pl, "done_bar", ""), presetDoneBarMax),
			MaxPasses:            int(mapNum(pl, "max_passes", 0)),
			MaxAttemptsPerPass:   int(mapNum(pl, "max_attempts_per_pass", 2)),
			MaxCostUSD:           mapNum(pl, "max_cost_usd", 0.0),
			MaxTotalCostUSD:      mapNum(pl, "max_total_cost_usd", 0.0),
			GateTTLH:             int(mapNum(pl, "gate_ttl_h", 0)),
			ParkedReleasesSlot:   mapBool(pl, "parked_releases_slot", true),
			UnknownContextTokens: int(mapNum(pl, "unknown_context_tokens", 0)),
		}
	}

	if p.ChairmanEnabled && p.Chairman == "" {
		return PresetValidateResponse{
			Valid:             false,
			ErrorCode:         "chairman_required",
			RemovedAggregator: removedAgg,
		}
	}
	if len(p.Seats) <= 1 && (p.ChairmanEnabled || p.Chairman != "" || p.Discussion) {
		return PresetValidateResponse{
			Valid:             false,
			ErrorCode:         "single_seat_disallowed",
			RemovedAggregator: removedAgg,
		}
	}

	return PresetValidateResponse{
		Valid:             true,
		RemovedAggregator: removedAgg,
		Preset:            &p,
	}
}

func handlePresetValidate(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	var req PresetValidateRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	encoded, err := jsonx.MarshalBounded(ValidatePresetJSON(req.Body, req.URLName), int(ring.ModuleMessageMaxBody))
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
