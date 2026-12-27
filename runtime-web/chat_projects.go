package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"strings"
)

type chatProject struct {
	Name      string `json:"name"`
	Root      string `json:"root"`
	ScannedAt string `json:"scanned_at,omitempty"`
	Current   bool   `json:"current,omitempty"`
}

// handleChatProjects returns indexed projects plus the webchat process cwd fallback.
func (s *server) handleChatProjects(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}

	currentRoot, err := resolveProjectRoot("")
	if err != nil {
		currentRoot = "."
	}
	projects := []chatProject{{
		Name:    projectName(currentRoot),
		Root:    currentRoot,
		Current: true,
	}}
	seen := map[string]bool{currentRoot: true}

	if s.cfg != nil {
		if resp, err := s.socketCallForRequest(r, map[string]any{"method": "index.list"}); err == nil && resp != nil {
			var payload struct {
				Projects []chatProject `json:"projects"`
			}
			if raw, ok := resp["projects"]; ok && json.Unmarshal(raw, &payload.Projects) == nil {
				for _, project := range payload.Projects {
					root, err := resolveProjectRoot(project.Root)
					if err != nil || seen[root] {
						continue
					}
					project.Root = root
					if project.Name == "" {
						project.Name = projectName(root)
					}
					projects = append(projects, project)
					seen[root] = true
				}
			}
		}
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"current_root": currentRoot,
		"projects":     projects,
	})
}

func projectName(root string) string {
	name := filepath.Base(root)
	if name == "." || name == string(filepath.Separator) || name == "" {
		return root
	}
	return name
}

func resolveProjectRoot(raw string) (string, error) {
	root := strings.TrimSpace(raw)
	if root == "" {
		cwd, err := os.Getwd()
		if err != nil {
			return "", fmt.Errorf("failed to resolve working directory")
		}
		root = cwd
	}
	if !filepath.IsAbs(root) {
		return "", fmt.Errorf("project path must be absolute")
	}
	clean := filepath.Clean(root)
	st, err := os.Stat(clean)
	if err != nil {
		return "", fmt.Errorf("project path is not accessible")
	}
	if !st.IsDir() {
		return "", fmt.Errorf("project path is not a directory")
	}
	return clean, nil
}

// handleBootstrapStatus checks if .aimee-rules exists in the selected project.
func (s *server) handleBootstrapStatus(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}

	cwd, err := resolveProjectRoot(r.URL.Query().Get("cwd"))
	if err != nil {
		writeJSONError(w, http.StatusBadRequest, err.Error())
		return
	}

	_, statErr := os.Stat(filepath.Join(cwd, ".aimee-rules"))
	hasRules := statErr == nil

	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]any{
		"has_rules": hasRules,
		"stacks":    []any{},
	})
}

const generatedRulesContent = `# Aimee Rules

- Follow the repository's existing architecture and conventions.
- Keep changes scoped to the requested behavior.
- Run the most relevant local checks before considering work complete.
`

// handleChatInitRules creates .aimee-rules for POST /api/chat/init-rules.
func (s *server) handleChatInitRules(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSONError(w, http.StatusMethodNotAllowed, "method not allowed")
		return
	}

	var req struct {
		Cwd string `json:"cwd"`
	}
	_ = decodeBoundedJSON(r, &req)

	cwd, err := resolveProjectRoot(req.Cwd)
	if err != nil {
		writeJSONError(w, http.StatusBadRequest, err.Error())
		return
	}
	rulesPath := filepath.Join(cwd, ".aimee-rules")
	created := false

	file, err := os.OpenFile(rulesPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0644)
	if err == nil {
		if _, err = file.WriteString(generatedRulesContent); err != nil {
			_ = file.Close()
			writeJSONError(w, http.StatusInternalServerError, "failed to write .aimee-rules")
			return
		}
		if err = file.Close(); err != nil {
			writeJSONError(w, http.StatusInternalServerError, "failed to close .aimee-rules")
			return
		}
		created = true
	} else if !os.IsExist(err) {
		writeJSONError(w, http.StatusInternalServerError, "failed to create .aimee-rules")
		return
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"ok":             true,
		"status":         "ok",
		"created":        created,
		"already_exists": !created,
	})
}
