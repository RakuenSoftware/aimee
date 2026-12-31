package main

import (
	"net/http"
)

func (s *server) proxyProviderConnection(w http.ResponseWriter, r *http.Request, path string) {
	var body []byte
	if r.Method == http.MethodPost {
		if !sameOriginRequest(r) {
			writeJSONError(w, http.StatusForbidden, "cross-origin provider request rejected")
			return
		}
		var ok bool
		body, ok = readBoundedBody(w, r, 1<<16)
		if !ok {
			return
		}
	}
	// Provider credentials use the same attested webuser hop as model.add --key.
	s.proxyV1JSON(w, r, r.Method, path, body, r.Method == http.MethodPost, "provider service unreachable")
}

func (s *server) handleProviderConnections(w http.ResponseWriter, r *http.Request) {
	s.proxyProviderConnection(w, r, "/v1/provider/connections")
}
func (s *server) handleProviderSaveConnection(w http.ResponseWriter, r *http.Request) {
	s.proxyProviderConnection(w, r, "/v1/provider/save_connection")
}
func (s *server) handleProviderRemoveConnection(w http.ResponseWriter, r *http.Request) {
	s.proxyProviderConnection(w, r, "/v1/provider/remove_connection")
}

func (s *server) handleProviderConnectionModels(w http.ResponseWriter, r *http.Request) {
	s.proxyProviderConnection(w, r, "/v1/provider/connection_models")
}
