package workspace

import (
	"encoding/json"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"go.yaml.in/yaml/v3"
)

const (
	EventManifestParse uint32 = 7172
	StageManifestParse uint32 = 4

	manifestMaxRepos   = 32
	manifestMaxDepCmds = 16
	manifestMaxSecrets = 16
	manifestDepCmdMax  = 511
)

type ManifestParseRequest struct {
	Version int    `json:"version"`
	YAML    string `json:"yaml"`
}

type ManifestRepo struct {
	ID   string `json:"id,omitempty"`
	URL  string `json:"url"`
	Path string `json:"path,omitempty"`
}

type ManifestSecret struct {
	Name        string `json:"name"`
	Description string `json:"description,omitempty"`
}

type ManifestParseResponse struct {
	Valid         bool             `json:"valid"`
	ID            string           `json:"id,omitempty"`
	Repos         []ManifestRepo   `json:"repos,omitempty"`
	DepCmds       []string         `json:"dep_cmds,omitempty"`
	Secrets       []ManifestSecret `json:"secrets,omitempty"`
	Index         bool             `json:"index"`
	GenerateRules bool             `json:"generate_rules"`
}

func manifestStableIDOk(id string) bool {
	if len(id) == 0 || len(id) >= 128 {
		return false
	}
	for i := 0; i < len(id); i++ {
		c := id[i]
		if !asciiAlphanumeric(c) && c != '.' && c != '_' && c != ':' && c != '/' &&
			c != '@' && c != '+' && c != '-' {
			return false
		}
	}
	return true
}

func yamlMapLookup(m *yaml.Node, key string) *yaml.Node {
	if m == nil || m.Kind != yaml.MappingNode {
		return nil
	}
	for i := 0; i+1 < len(m.Content); i += 2 {
		if m.Content[i].Value == key {
			return m.Content[i+1]
		}
	}
	return nil
}

func yamlStrictString(n *yaml.Node) (string, bool) {
	if n == nil || n.Kind != yaml.ScalarNode || n.Tag != "!!str" || n.Value == "" {
		return "", false
	}
	return n.Value, true
}

func yamlStrictBool(n *yaml.Node) (bool, bool) {
	if n == nil || n.Kind != yaml.ScalarNode {
		return false, false
	}
	if n.Tag == "!!bool" {
		var b bool
		if err := n.Decode(&b); err == nil {
			return b, true
		}
	}
	// C yaml.c treats unquoted yes/no as booleans in addition to true/false.
	if n.Tag == "!!str" && n.Style == 0 {
		switch strings.ToLower(n.Value) {
		case "yes":
			return true, true
		case "no":
			return false, true
		}
	}
	return false, false
}

func appendDepPkg(cmd, pkg string) string {
	cur := len(cmd)
	if cur > 0 && cur+1 <= manifestDepCmdMax {
		cmd += " "
		cur++
	}
	if cur+len(pkg) <= manifestDepCmdMax {
		cmd += pkg
	}
	return cmd
}

func parseLangDeps(langNode *yaml.Node, out *ManifestParseResponse) {
	if langNode == nil || langNode.Kind != yaml.MappingNode {
		return
	}
	for i := 0; i+1 < len(langNode.Content); i += 2 {
		pm := langNode.Content[i].Value
		if pm == "" {
			continue
		}
		pmVal := langNode.Content[i+1]

		var prefix string
		switch pm {
		case "apt", "apt-get":
			prefix = "apt-get install -y"
		case "pip", "pip3":
			prefix = "pip install"
		case "npm":
			prefix = "npm install"
		case "cargo":
			prefix = "cargo add"
		case "brew":
			prefix = "brew install"
		default:
			prefix = pm + " install"
		}
		if len(prefix) > 127 {
			prefix = prefix[:127]
		}

		cmd := prefix
		hasPkg := false
		if pmVal != nil && pmVal.Kind == yaml.SequenceNode {
			for _, pkg := range pmVal.Content {
				if pkg.Kind != yaml.ScalarNode || pkg.Tag != "!!str" {
					continue
				}
				pname := pkg.Value
				if pm == "npm" && pname == "install" {
					continue
				}
				cmd = appendDepPkg(cmd, pname)
				hasPkg = true
			}
		}

		if pm == "npm" && !hasPkg {
			cmd = "npm install"
			hasPkg = true
		}

		if (hasPkg || len(cmd) > len(prefix)) && len(out.DepCmds) < manifestMaxDepCmds {
			out.DepCmds = append(out.DepCmds, cmd)
		}
	}
}

// ParseWorkspaceManifest parses aimee.workspace.yaml with full parity against
// src/modules/workspace/workspace_manifest.c.
func ParseWorkspaceManifest(rawYAML string) ManifestParseResponse {
	var doc yaml.Node
	if err := yaml.Unmarshal([]byte(rawYAML), &doc); err != nil {
		return ManifestParseResponse{Valid: false}
	}

	out := ManifestParseResponse{
		Valid:         true,
		Index:         true,
		GenerateRules: true,
	}
	if doc.Kind == 0 || len(doc.Content) == 0 {
		return out
	}
	root := doc.Content[0]
	if root.Kind != yaml.MappingNode {
		return out
	}

	if idNode := yamlMapLookup(root, "id"); idNode != nil {
		id, ok := yamlStrictString(idNode)
		if !ok || !manifestStableIDOk(id) {
			return ManifestParseResponse{Valid: false}
		}
		out.ID = id
	}

	if reposNode := yamlMapLookup(root, "repos"); reposNode != nil && reposNode.Kind == yaml.SequenceNode {
		for _, entry := range reposNode.Content {
			if len(out.Repos) >= manifestMaxRepos {
				break
			}
			if entry.Kind != yaml.MappingNode {
				continue
			}

			var repoID string
			idNode := yamlMapLookup(entry, "id")
			if idNode != nil {
				id, ok := yamlStrictString(idNode)
				if !ok || !manifestStableIDOk(id) {
					return ManifestParseResponse{Valid: false}
				}
				repoID = id
			}

			urlNode := yamlMapLookup(entry, "url")
			urlVal, ok := yamlStrictString(urlNode)
			if !ok {
				if idNode != nil {
					return ManifestParseResponse{Valid: false}
				}
				continue
			}

			var pathVal string
			if pathNode := yamlMapLookup(entry, "path"); pathNode != nil {
				if p, pok := yamlStrictString(pathNode); pok {
					pathVal = p
				}
			}

			out.Repos = append(out.Repos, ManifestRepo{
				ID:   repoID,
				URL:  urlVal,
				Path: pathVal,
			})
		}
	}

	if out.ID != "" && !manifestStableIDOk(out.ID) {
		return ManifestParseResponse{Valid: false}
	}
	seenIDs := make(map[string]struct{}, len(out.Repos)+1)
	if out.ID != "" {
		seenIDs[out.ID] = struct{}{}
	}
	for _, repo := range out.Repos {
		if repo.ID == "" {
			continue
		}
		if !manifestStableIDOk(repo.ID) {
			return ManifestParseResponse{Valid: false}
		}
		if _, dup := seenIDs[repo.ID]; dup {
			return ManifestParseResponse{Valid: false}
		}
		seenIDs[repo.ID] = struct{}{}
	}

	if depsNode := yamlMapLookup(root, "dependencies"); depsNode != nil && depsNode.Kind == yaml.MappingNode {
		for i := 0; i+1 < len(depsNode.Content); i += 2 {
			parseLangDeps(depsNode.Content[i+1], &out)
		}
	}

	if secretsNode := yamlMapLookup(root, "secrets"); secretsNode != nil && secretsNode.Kind == yaml.SequenceNode {
		for _, entry := range secretsNode.Content {
			if len(out.Secrets) >= manifestMaxSecrets {
				break
			}
			if entry.Kind != yaml.MappingNode {
				continue
			}
			name, ok := yamlStrictString(yamlMapLookup(entry, "name"))
			if !ok {
				continue
			}
			desc, _ := yamlStrictString(yamlMapLookup(entry, "description"))
			out.Secrets = append(out.Secrets, ManifestSecret{
				Name:        name,
				Description: desc,
			})
		}
	}

	if qsNode := yamlMapLookup(root, "quickstart"); qsNode != nil && qsNode.Kind == yaml.MappingNode {
		if b, ok := yamlStrictBool(yamlMapLookup(qsNode, "index")); ok {
			out.Index = b
		}
		if b, ok := yamlStrictBool(yamlMapLookup(qsNode, "generate_rules")); ok {
			out.GenerateRules = b
		}
	}

	return out
}

func handleManifestParse(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req ManifestParseRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	resp := ParseWorkspaceManifest(req.YAML)
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
