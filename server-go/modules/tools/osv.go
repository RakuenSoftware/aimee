package tools

import (
	"encoding/json"
	"path"
	"strings"
)

// OSVTarget identifies a package-manager target inferred from an MCP launch argv.
type OSVTarget struct {
	Ecosystem string `json:"ecosystem"`
	Name      string `json:"name"`
	Version   string `json:"version,omitempty"`
}

func skipArgvFlags(argv []string, start int) string {
	for i := start; i < len(argv); i++ {
		arg := argv[i]
		if arg == "" || strings.HasPrefix(arg, "-") {
			continue
		}
		return arg
	}
	return ""
}

func splitPackageVersion(raw string) (string, string) {
	if raw == "" {
		return "", ""
	}
	at := -1
	if strings.HasPrefix(raw, "@") {
		if slash := strings.IndexByte(raw, '/'); slash >= 0 {
			if idx := strings.IndexByte(raw[slash+1:], '@'); idx >= 0 {
				at = slash + 1 + idx
			}
		}
	} else {
		at = strings.IndexByte(raw, '@')
	}
	if at > 0 && at+1 < len(raw) {
		return raw[:at], raw[at+1:]
	}
	return raw, ""
}

// OSVInferTargetFromArgv extracts the package ecosystem, name, and optional
// version from npx/bunx/pnpm dlx/uvx/uv tool run invocations.
func OSVInferTargetFromArgv(argv []string) (OSVTarget, bool) {
	if len(argv) == 0 || argv[0] == "" {
		return OSVTarget{}, false
	}
	cmd := path.Base(argv[0])
	var ecosystem, pkg string
	switch cmd {
	case "npx", "bunx":
		ecosystem = "npm"
		pkg = skipArgvFlags(argv, 1)
	case "pnpm":
		if len(argv) < 3 || argv[1] != "dlx" {
			return OSVTarget{}, false
		}
		ecosystem = "npm"
		pkg = skipArgvFlags(argv, 2)
	case "uvx":
		ecosystem = "PyPI"
		pkg = skipArgvFlags(argv, 1)
	case "uv":
		if len(argv) < 4 || argv[1] != "tool" || argv[2] != "run" {
			return OSVTarget{}, false
		}
		ecosystem = "PyPI"
		pkg = skipArgvFlags(argv, 3)
	default:
		return OSVTarget{}, false
	}
	name, version := splitPackageVersion(pkg)
	if name == "" {
		return OSVTarget{}, false
	}
	return OSVTarget{Ecosystem: ecosystem, Name: name, Version: version}, true
}

// OSVResponseHasMalware inspects an OSV API JSON response body for MAL-*
// malware advisories and returns (true, comma-separated IDs) when present.
func OSVResponseHasMalware(raw []byte) (bool, string) {
	if len(raw) == 0 {
		return false, ""
	}
	var doc struct {
		Vulns []struct {
			ID string `json:"id"`
		} `json:"vulns"`
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		return false, ""
	}
	var ids []string
	for _, v := range doc.Vulns {
		if strings.HasPrefix(v.ID, "MAL-") {
			ids = append(ids, v.ID)
		}
	}
	if len(ids) == 0 {
		return false, ""
	}
	return true, strings.Join(ids, ", ")
}
