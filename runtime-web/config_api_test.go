package main

import (
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
)

// The server reserves some config keys (the memory backend, roundtable policy)
// for the appliance administrator and judges them by X-Aimee-Webuser. Without
// it, a dashboard save reaches the server as an anonymous local caller and the
// administrator's own save is refused.
func TestConfigSaveForwardsSignedInAccount(t *testing.T) {
	for _, tc := range []struct {
		name, body, key string
		handler         func(*server) http.HandlerFunc
	}{
		{"config set", `{"key":"memory.backend","value":{"engine":"native","endpoint":"","auth":"bearer"}}`,
			`"memory.backend"`, func(s *server) http.HandlerFunc { return s.handleConfigSet }},
		{"settings", `{"key":"autonomous","value":true}`,
			`"autonomous"`, func(s *server) http.HandlerFunc { return s.handleSettings }},
	} {
		t.Run(tc.name, func(t *testing.T) {
			var gotPath, gotUser, gotBody string
			upstream := http.NewServeMux()
			upstream.HandleFunc("/v1/config/set", func(w http.ResponseWriter, r *http.Request) {
				gotPath, gotUser = r.URL.Path, r.Header.Get("X-Aimee-Webuser")
				data, _ := io.ReadAll(r.Body)
				gotBody = string(data)
				fmt.Fprint(w, `{"status":"ok"}`)
			})
			s := &server{cfg: startFakeV1(t, upstream)}
			req := withUser(httptest.NewRequest(http.MethodPost, "/api/config/set", strings.NewReader(tc.body)), "virant")
			rec := httptest.NewRecorder()
			tc.handler(s)(rec, req)
			waitFakeV1(t)
			if rec.Code != http.StatusOK {
				t.Fatalf("status=%d body=%q", rec.Code, rec.Body.String())
			}
			if gotPath != "/v1/config/set" || gotUser != "virant" {
				t.Fatalf("forwarded path=%q user=%q, want the signed-in account", gotPath, gotUser)
			}
			if !strings.Contains(gotBody, tc.key) {
				t.Fatalf("forwarded body=%q", gotBody)
			}
		})
	}
}

func TestSettingsGetUsesSingleConfigShowCall(t *testing.T) {
	var configShowCalls, configGetCalls atomic.Int32
	upstream := http.NewServeMux()
	upstream.HandleFunc("/v1/config", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet {
			w.WriteHeader(http.StatusMethodNotAllowed)
			return
		}
		configShowCalls.Add(1)
		fmt.Fprint(w, `{"status":"ok","config":{"autonomous":true,"reasoning_cap_enabled":false,"max_iterations":12,"kb_fusion_mode":"dynamic_alpha","default_persona":"architect"}}`)
	})
	upstream.HandleFunc("/v1/config/get", func(w http.ResponseWriter, r *http.Request) {
		configGetCalls.Add(1)
		w.WriteHeader(http.StatusInternalServerError)
	})
	upstream.HandleFunc("/v1/personas", func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, `{"personas":[{"name":"engineer"},{"name":"architect"}]}`)
	})

	s := &server{cfg: startFakeV1(t, upstream)}
	req := withUser(httptest.NewRequest(http.MethodGet, "/api/settings", nil), "virant")
	rec := httptest.NewRecorder()
	s.handleSettings(rec, req)
	waitFakeV1(t)

	if rec.Code != http.StatusOK {
		t.Fatalf("status=%d body=%q", rec.Code, rec.Body.String())
	}
	if configShowCalls.Load() != 1 || configGetCalls.Load() != 0 {
		t.Fatalf("expected 1 GET /v1/config and 0 POST /v1/config/get, got show=%d get=%d",
			configShowCalls.Load(), configGetCalls.Load())
	}
	var resp struct {
		Fields []struct {
			Key   string      `json:"key"`
			Value interface{} `json:"value"`
		} `json:"fields"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &resp); err != nil {
		t.Fatalf("unmarshal response: %v", err)
	}
	got := map[string]interface{}{}
	for _, f := range resp.Fields {
		got[f.Key] = f.Value
	}
	if got["autonomous"] != true || got["reasoning_cap_enabled"] != false ||
		got["max_iterations"] != float64(12) || got["kb_fusion_mode"] != "dynamic_alpha" ||
		got["default_persona"] != "architect" {
		t.Fatalf("unexpected settings values: %+v", got)
	}
}
