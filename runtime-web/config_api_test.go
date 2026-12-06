package main

import (
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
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
