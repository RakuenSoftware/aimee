package kb

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"path"
	"regexp"
	"strings"
)

// CodeDefinition mirrors definition_t from src/headers/index.h.
type CodeDefinition struct {
	Name    string `json:"name"`
	Kind    string `json:"kind"`
	Line    int    `json:"line"`
	LineEnd int    `json:"line_end"`
}

// CodeImport represents an extracted import/include statement.
type CodeImport struct {
	Path  string `json:"path"`
	IsSys bool   `json:"is_sys,omitempty"`
}

// CodeCallRef mirrors call_ref_t from src/headers/index.h.
type CodeCallRef struct {
	Caller string `json:"caller"`
	Callee string `json:"callee"`
	Line   int    `json:"line"`
}

// CodeExtractResult bundles all extracted code-intelligence facts for one file.
type CodeExtractResult struct {
	Supported   bool             `json:"supported"`
	Imports     []CodeImport     `json:"imports,omitempty"`
	Exports     []string         `json:"exports,omitempty"`
	Routes      []string         `json:"routes,omitempty"`
	Definitions []CodeDefinition `json:"definitions,omitempty"`
	Calls       []CodeCallRef    `json:"calls,omitempty"`
}

var supportedExtractorExts = map[string]string{
	".c": "c", ".h": "c", ".cpp": "c", ".cc": "c", ".cxx": "c", ".hpp": "c", ".hh": "c",
	".go": "go",
	".py": "py",
	".js": "js", ".jsx": "js", ".mjs": "js", ".cjs": "js", ".ts": "js", ".tsx": "js", ".mts": "js",
	".rs":   "rust",
	".java": "java",
	".cs":   "cs",
	".rb":   "ruby",
	".kt":   "kotlin", ".kts": "kotlin",
	".swift": "swift",
	".php":   "php",
	".sh":    "sh", ".bash": "sh",
	".dart": "dart",
	".lua":  "lua",
	".css":  "css",
}

func normalizeExt(ext string) string {
	e := strings.ToLower(strings.TrimSpace(ext))
	if e != "" && !strings.HasPrefix(e, ".") {
		e = "." + e
	}
	return e
}

// HasExtractor reports whether the Go code extractor supports the file extension.
func HasExtractor(ext string) bool {
	_, ok := supportedExtractorExts[normalizeExt(ext)]
	return ok
}

var (
	reCInclude     = regexp.MustCompile(`^\s*#\s*include\s*([<"])([^>"]+)[>"]`)
	reCDefine      = regexp.MustCompile(`^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)`)
	reCFuncDef     = regexp.MustCompile(`^(?:[A-Za-z_][A-Za-z0-9_*\s]+?)\s+\*?([A-Za-z_][A-Za-z0-9_]*)\s*\([^;]*\)\s*(?:\{|$)`)
	reGoImport     = regexp.MustCompile(`^\s*(?:import\s+)?(?:[A-Za-z_][A-Za-z0-9_]*\s+|\.\s+|_\s+)?"([^"]+)"`)
	reGoFunc       = regexp.MustCompile(`^\s*func\s+(?:\([^)]*\)\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*\(`)
	reGoType       = regexp.MustCompile(`^\s*type\s+([A-Za-z_][A-Za-z0-9_]*)\s+(struct|interface|\S+)`)
	rePyImport     = regexp.MustCompile(`^\s*(?:from\s+([A-Za-z0-9_.]+)\s+import|import\s+([A-Za-z0-9_.]+))`)
	rePyDef        = regexp.MustCompile(`^\s*(?:async\s+)?(def|class)\s+([A-Za-z_][A-Za-z0-9_]*)`)
	reJSImport     = regexp.MustCompile(`(?:import\s+.*?\s+from\s+|require\s*\(\s*)['"]([^'"]+)['"]`)
	reJSExport     = regexp.MustCompile(`^\s*export\s+(?:default\s+)?(?:async\s+)?(?:function|class|const|let|var|type|interface|enum)\s+([A-Za-z_$][A-Za-z0-9_$]*)`)
	reJSDef        = regexp.MustCompile(`^\s*(?:export\s+)?(?:default\s+)?(?:async\s+)?(function|class|interface|type)\s+([A-Za-z_$][A-Za-z0-9_$]*)`)
	reRustUse      = regexp.MustCompile(`^\s*(?:pub\s+)?use\s+([^;]+);`)
	reRustDef      = regexp.MustCompile(`^\s*(?:pub(?:\([^)]*\))?\s+)?(?:async\s+)?(fn|struct|enum|trait|impl)\s+([A-Za-z_][A-Za-z0-9_]*)`)
	reJavaImport   = regexp.MustCompile(`^\s*import\s+(?:static\s+)?([A-Za-z0-9_.*]+)\s*;`)
	reJavaDef      = regexp.MustCompile(`^\s*(?:public|private|protected)?\s*(?:static\s+)?(?:final\s+)?(class|interface|enum|record)\s+([A-Za-z_][A-Za-z0-9_]*)`)
	reRouteLiteral = regexp.MustCompile(`(?:HandleFunc|Handle|Get|Post|Put|Delete|Patch|route)\s*\(\s*["']([^"']*/[^"']*)["']`)
	reCallExpr     = regexp.MustCompile(`\b([A-Za-z_][A-Za-z0-9_]*)\s*\(`)
)

var nonCallKeywords = map[string]bool{
	"if": true, "for": true, "while": true, "switch": true, "return": true,
	"sizeof": true, "typeof": true, "catch": true, "func": true, "def": true,
	"function": true, "class": true, "else": true, "elif": true, "match": true,
}

func computeDefEndLine(lines []string, startLine int, lang string) int {
	idx := startLine - 1
	if idx < 0 || idx >= len(lines) {
		return startLine
	}
	if lang == "py" {
		baseIndent := len(lines[idx]) - len(strings.TrimLeft(lines[idx], " \t"))
		end := startLine
		for i := idx + 1; i < len(lines); i++ {
			trimmed := strings.TrimSpace(lines[i])
			if trimmed == "" || strings.HasPrefix(trimmed, "#") {
				continue
			}
			indent := len(lines[i]) - len(strings.TrimLeft(lines[i], " \t"))
			if indent <= baseIndent {
				break
			}
			end = i + 1
		}
		return end
	}
	depth := 0
	opened := false
	for i := idx; i < len(lines); i++ {
		for _, ch := range lines[i] {
			if ch == '{' {
				depth++
				opened = true
			} else if ch == '}' {
				depth--
				if opened && depth <= 0 {
					return i + 1
				}
			}
		}
		if !opened && i > idx+4 {
			return startLine
		}
	}
	return startLine
}

// ExtractCode runs pure-Go multi-language symbol, import, export, route, and
// call extraction matching src/extractors*.c semantics.
func ExtractCode(ext, content string, maxItems int) CodeExtractResult {
	lang, ok := supportedExtractorExts[normalizeExt(ext)]
	if !ok {
		return CodeExtractResult{Supported: false}
	}
	if maxItems <= 0 {
		maxItems = 256
	}
	res := CodeExtractResult{Supported: true}
	lines := strings.Split(content, "\n")
	seenImp := map[string]bool{}
	seenExp := map[string]bool{}
	seenRoute := map[string]bool{}
	currentFunc := ""
	inGoImportBlock := false

	addImp := func(p string, isSys bool) {
		p = strings.TrimSpace(p)
		if p == "" || seenImp[p] || len(res.Imports) >= maxItems {
			return
		}
		seenImp[p] = true
		res.Imports = append(res.Imports, CodeImport{Path: p, IsSys: isSys})
	}
	addExp := func(name string) {
		if name == "" || seenExp[name] || len(res.Exports) >= maxItems {
			return
		}
		seenExp[name] = true
		res.Exports = append(res.Exports, name)
	}
	addDef := func(name, kind string, line int) {
		if name == "" || len(res.Definitions) >= maxItems {
			return
		}
		endLine := computeDefEndLine(lines, line, lang)
		res.Definitions = append(res.Definitions, CodeDefinition{
			Name: name, Kind: kind, Line: line, LineEnd: endLine,
		})
		if kind == "function" || kind == "method" {
			currentFunc = name
		}
	}

	for idx, line := range lines {
		lineno := idx + 1
		trimmed := strings.TrimSpace(line)
		if trimmed == "" {
			continue
		}

		hasParen := strings.IndexByte(line, '(') >= 0
		if hasParen && len(res.Routes) < maxItems && strings.IndexByte(line, '/') >= 0 &&
			(strings.IndexByte(line, '"') >= 0 || strings.IndexByte(line, '\'') >= 0) {
			if m := reRouteLiteral.FindStringSubmatch(line); len(m) == 2 && !seenRoute[m[1]] {
				seenRoute[m[1]] = true
				res.Routes = append(res.Routes, m[1])
			}
		}

		switch lang {
		case "c":
			if trimmed[0] == '#' {
				if m := reCInclude.FindStringSubmatch(line); len(m) == 3 {
					addImp(m[2], m[1] == "<")
				} else if m := reCDefine.FindStringSubmatch(line); len(m) == 2 {
					addDef(m[1], "macro", lineno)
				}
			} else if hasParen && !strings.HasPrefix(trimmed, "//") && !strings.HasPrefix(trimmed, "*") {
				isStatic := strings.HasPrefix(trimmed, "static ")
				if m := reCFuncDef.FindStringSubmatch(line); len(m) == 2 && !nonCallKeywords[m[1]] {
					addDef(m[1], "function", lineno)
					if !isStatic {
						addExp(m[1])
					}
				}
			}
		case "go":
			if strings.HasPrefix(trimmed, "import (") {
				inGoImportBlock = true
			} else if inGoImportBlock && trimmed == ")" {
				inGoImportBlock = false
			} else if inGoImportBlock || strings.HasPrefix(trimmed, "import ") {
				if strings.IndexByte(line, '"') >= 0 {
					if m := reGoImport.FindStringSubmatch(line); len(m) == 2 {
						addImp(m[1], !strings.Contains(m[1], "."))
					}
				}
			} else if hasParen && strings.HasPrefix(trimmed, "func ") {
				if m := reGoFunc.FindStringSubmatch(line); len(m) == 2 {
					addDef(m[1], "function", lineno)
					if m[1][0] >= 'A' && m[1][0] <= 'Z' {
						addExp(m[1])
					}
				}
			} else if strings.HasPrefix(trimmed, "type ") {
				if m := reGoType.FindStringSubmatch(line); len(m) == 3 {
					addDef(m[1], "type", lineno)
					if m[1][0] >= 'A' && m[1][0] <= 'Z' {
						addExp(m[1])
					}
				}
			}
		case "py":
			if strings.HasPrefix(trimmed, "from ") || strings.HasPrefix(trimmed, "import ") {
				if m := rePyImport.FindStringSubmatch(line); len(m) == 3 {
					target := m[1]
					if target == "" {
						target = m[2]
					}
					addImp(target, !strings.HasPrefix(target, "."))
				}
			} else if strings.HasPrefix(trimmed, "def ") || strings.HasPrefix(trimmed, "class ") || strings.HasPrefix(trimmed, "async ") {
				if m := rePyDef.FindStringSubmatch(line); len(m) == 3 {
					kind := "function"
					if m[1] == "class" {
						kind = "class"
					}
					addDef(m[2], kind, lineno)
					if !strings.HasPrefix(m[2], "_") {
						addExp(m[2])
					}
				}
			}
		case "js":
			if (strings.IndexByte(line, '"') >= 0 || strings.IndexByte(line, '\'') >= 0) &&
				(strings.Contains(line, "import") || strings.Contains(line, "require")) {
				if m := reJSImport.FindStringSubmatch(line); len(m) == 2 {
					addImp(m[1], !strings.HasPrefix(m[1], "."))
				}
			}
			if strings.HasPrefix(trimmed, "export ") {
				if m := reJSExport.FindStringSubmatch(line); len(m) == 2 {
					addExp(m[1])
				}
			}
			if strings.Contains(line, "function") || strings.Contains(line, "class") ||
				strings.Contains(line, "interface") || strings.Contains(line, "type") {
				if m := reJSDef.FindStringSubmatch(line); len(m) == 3 {
					addDef(m[2], m[1], lineno)
				}
			}
		case "rust":
			if strings.IndexByte(line, ';') >= 0 && strings.Contains(trimmed, "use ") {
				if m := reRustUse.FindStringSubmatch(line); len(m) == 2 {
					addImp(m[1], !strings.HasPrefix(m[1], "crate::") && !strings.HasPrefix(m[1], "self::") && !strings.HasPrefix(m[1], "super::"))
				}
			} else if strings.Contains(trimmed, "fn ") || strings.Contains(trimmed, "struct ") ||
				strings.Contains(trimmed, "enum ") || strings.Contains(trimmed, "trait ") || strings.Contains(trimmed, "impl ") {
				if m := reRustDef.FindStringSubmatch(line); len(m) == 3 {
					kind := m[1]
					if kind == "fn" {
						kind = "function"
					}
					addDef(m[2], kind, lineno)
					if strings.HasPrefix(trimmed, "pub ") {
						addExp(m[2])
					}
				}
			}
		case "java", "cs", "kotlin", "swift", "php", "ruby", "dart", "lua", "sh":
			if strings.HasPrefix(trimmed, "import ") {
				if m := reJavaImport.FindStringSubmatch(line); len(m) == 2 {
					addImp(m[1], false)
				}
			}
			if strings.Contains(trimmed, "class ") || strings.Contains(trimmed, "interface ") ||
				strings.Contains(trimmed, "enum ") || strings.Contains(trimmed, "record ") {
				if m := reJavaDef.FindStringSubmatch(line); len(m) == 3 {
					addDef(m[2], m[1], lineno)
					if strings.Contains(trimmed, "public ") {
						addExp(m[2])
					}
				}
			} else if strings.HasPrefix(trimmed, "def ") || strings.HasPrefix(trimmed, "async ") {
				if m := rePyDef.FindStringSubmatch(line); len(m) == 3 {
					addDef(m[2], "function", lineno)
				}
			}
		}

		if hasParen && currentFunc != "" && len(res.Calls) < maxItems && !strings.HasPrefix(trimmed, "//") && !strings.HasPrefix(trimmed, "#") {
			for _, m := range reCallExpr.FindAllStringSubmatch(line, -1) {
				callee := m[1]
				if nonCallKeywords[callee] || callee == currentFunc {
					continue
				}
				if len(res.Calls) < maxItems {
					res.Calls = append(res.Calls, CodeCallRef{
						Caller: currentFunc,
						Callee: callee,
						Line:   lineno,
					})
				}
			}
		}
	}
	return res
}

// ImportIdentity normalizes a relative import against an importer path.
func ImportIdentity(importerPath, rawImport string) string {
	raw := strings.TrimSpace(rawImport)
	if raw == "" {
		return ""
	}
	if strings.HasPrefix(raw, "./") || strings.HasPrefix(raw, "../") {
		dir := path.Dir(strings.ReplaceAll(importerPath, "\\", "/"))
		return path.Clean(path.Join(dir, raw))
	}
	return path.Clean(strings.ReplaceAll(raw, "\\", "/"))
}

// MatchLine finds the 1-based line number matching a snippet (exact first, then
// whitespace-normalized fallback), matching src/code_match.c.
func MatchLine(content, snippet string) int {
	needle := strings.TrimSpace(snippet)
	if needle == "" {
		return 0
	}
	lines := strings.Split(content, "\n")
	for i, line := range lines {
		if strings.TrimSpace(line) == needle {
			return i + 1
		}
	}
	norm := func(s string) string { return strings.Join(strings.Fields(s), " ") }
	normNeedle := norm(needle)
	for i, line := range lines {
		if strings.Contains(norm(line), normNeedle) {
			return i + 1
		}
	}
	return 0
}

// FormatOutline formats an anchored symbol outline matching code_outline.c.
func FormatOutline(content, ext, snapshotID string) string {
	extracted := ExtractCode(ext, content, 256)
	lineCount := strings.Count(content, "\n") + 1
	var b strings.Builder
	if snapshotID != "" {
		fmt.Fprintf(&b, "# snapshot=%s lines=%d defs=%d\n", snapshotID, lineCount, len(extracted.Definitions))
	}
	for _, d := range extracted.Definitions {
		sum := sha256.Sum256([]byte(fmt.Sprintf("%d:%s", d.Line, d.Name)))
		tag := hex.EncodeToString(sum[:2])
		fmt.Fprintf(&b, "L%d-%d#%s %s %s\n", d.Line, d.LineEnd, tag, d.Kind, d.Name)
	}
	return b.String()
}
