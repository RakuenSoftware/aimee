package kb

import (
	"fmt"
	"regexp"
	"sort"
	"strings"
)

// GraphNodeKind extends the code graph with first-class route and storage nodes.
type GraphNodeKind string

const (
	NodeFile    GraphNodeKind = "file"
	NodeRoute   GraphNodeKind = "route"
	NodeStorage GraphNodeKind = "storage"
)

// GraphEdgeKind models handler-to-route and code-to-storage relationships.
type GraphEdgeKind string

const (
	EdgeImports      GraphEdgeKind = "imports"
	EdgeHandles      GraphEdgeKind = "handles"
	EdgeTouchesRead  GraphEdgeKind = "touches_read"
	EdgeTouchesWrite GraphEdgeKind = "touches_write"
)

type IndexedSourceFile struct {
	Path    string
	Content string
	Imports []string
}

type ArchNode struct {
	ID   string        `json:"id"`
	Kind GraphNodeKind `json:"kind"`
	Path string        `json:"path,omitempty"`
}

type ArchEdge struct {
	From string        `json:"from"`
	To   string        `json:"to"`
	Kind GraphEdgeKind `json:"kind"`
}

type CoverageGap struct {
	Path   string `json:"path"`
	Reason string `json:"reason"`
}

type ArchGraph struct {
	Nodes        map[string]ArchNode `json:"nodes"`
	Edges        []ArchEdge          `json:"edges"`
	CoverageGaps []CoverageGap       `json:"coverage_gaps,omitempty"`
}

// RepoOrientation is the compact, bounded session-start summary built purely
// from indexed graph evidence without live filesystem rescanning.
type RepoOrientation struct {
	FileCount     int           `json:"file_count"`
	RouteCount    int           `json:"route_count"`
	StorageCount  int           `json:"storage_count"`
	Cycles        [][]string    `json:"cycles,omitempty"`
	Hotspots      []string      `json:"hotspots,omitempty"`
	DepthOutliers []string      `json:"depth_outliers,omitempty"`
	CoverageGaps  []CoverageGap `json:"coverage_gaps,omitempty"`
}

type ImpactGroup struct {
	Distance    int      `json:"distance"`
	Criticality string   `json:"criticality"` // high (route/storage) | normal
	Nodes       []string `json:"nodes"`
}

var (
	goRouteRE              = regexp.MustCompile(`HandleFunc\s*\(\s*"([^"]+)"`)
	expressRouteRE         = regexp.MustCompile(`\b(?:app|router)\.(get|post|put|delete|patch)\s*\(\s*['"]([^'"]+)['"]`)
	pyRouteRE              = regexp.MustCompile(`@(?:app|router)\.(get|post|put|delete)\s*\(\s*['"]([^'"]+)['"]`)
	sqlReadRE              = regexp.MustCompile(`(?i)\bFROM\s+([a-zA-Z_][a-zA-Z0-9_]*)`)
	sqlWriteRE             = regexp.MustCompile(`(?i)\b(?:INSERT\s+INTO|UPDATE|DELETE\s+FROM)\s+([a-zA-Z_][a-zA-Z0-9_]*)`)
	unsupportedFrameworkRE = regexp.MustCompile(`(?:@RequestMapping|\bRails\.application\.routes|\bPhoenix\.Router)\b`)
)

// ExtractArchGraph extracts first-class route and storage nodes (`handles`,
// `touches_read`, `touches_write`) and reports unsupported framework idioms as
// explicit coverage gaps — using only indexed file payloads.
func ExtractArchGraph(files []IndexedSourceFile) *ArchGraph {
	g := &ArchGraph{Nodes: make(map[string]ArchNode)}
	seenEdge := make(map[string]struct{})
	addEdge := func(from, to string, kind GraphEdgeKind) {
		k := from + "|" + to + "|" + string(kind)
		if _, ok := seenEdge[k]; ok {
			return
		}
		seenEdge[k] = struct{}{}
		g.Edges = append(g.Edges, ArchEdge{From: from, To: to, Kind: kind})
	}

	for _, f := range files {
		g.Nodes[f.Path] = ArchNode{ID: f.Path, Kind: NodeFile, Path: f.Path}
		for _, imp := range f.Imports {
			g.Nodes[imp] = ArchNode{ID: imp, Kind: NodeFile, Path: imp}
			addEdge(f.Path, imp, EdgeImports)
		}

		for _, m := range goRouteRE.FindAllStringSubmatch(f.Content, -1) {
			rid := "route:" + m[1]
			g.Nodes[rid] = ArchNode{ID: rid, Kind: NodeRoute, Path: f.Path}
			addEdge(f.Path, rid, EdgeHandles)
		}
		for _, m := range expressRouteRE.FindAllStringSubmatch(f.Content, -1) {
			rid := "route:" + strings.ToUpper(m[1]) + " " + m[2]
			g.Nodes[rid] = ArchNode{ID: rid, Kind: NodeRoute, Path: f.Path}
			addEdge(f.Path, rid, EdgeHandles)
		}
		for _, m := range pyRouteRE.FindAllStringSubmatch(f.Content, -1) {
			rid := "route:" + strings.ToUpper(m[1]) + " " + m[2]
			g.Nodes[rid] = ArchNode{ID: rid, Kind: NodeRoute, Path: f.Path}
			addEdge(f.Path, rid, EdgeHandles)
		}
		for _, m := range sqlReadRE.FindAllStringSubmatch(f.Content, -1) {
			sid := "storage:" + strings.ToLower(m[1])
			g.Nodes[sid] = ArchNode{ID: sid, Kind: NodeStorage}
			addEdge(f.Path, sid, EdgeTouchesRead)
		}
		for _, m := range sqlWriteRE.FindAllStringSubmatch(f.Content, -1) {
			sid := "storage:" + strings.ToLower(m[1])
			g.Nodes[sid] = ArchNode{ID: sid, Kind: NodeStorage}
			addEdge(f.Path, sid, EdgeTouchesWrite)
		}
		if m := unsupportedFrameworkRE.FindString(f.Content); m != "" {
			g.CoverageGaps = append(g.CoverageGaps, CoverageGap{
				Path:   f.Path,
				Reason: fmt.Sprintf("unsupported route idiom: %s", m),
			})
		}
	}
	return g
}

// BuildRepoOrientation computes surface counts, import cycles, hotspots, and
// depth outliers solely from the indexed ArchGraph.
func BuildRepoOrientation(g *ArchGraph, maxHotspots int) RepoOrientation {
	if maxHotspots <= 0 {
		maxHotspots = 5
	}
	var out RepoOrientation
	out.CoverageGaps = append(out.CoverageGaps, g.CoverageGaps...)

	deg := make(map[string]int)
	adj := make(map[string][]string)
	for id, n := range g.Nodes {
		switch n.Kind {
		case NodeFile:
			out.FileCount++
		case NodeRoute:
			out.RouteCount++
		case NodeStorage:
			out.StorageCount++
		}
		if strings.Count(id, "/") >= 4 {
			out.DepthOutliers = append(out.DepthOutliers, id)
		}
	}
	sort.Strings(out.DepthOutliers)

	for _, e := range g.Edges {
		deg[e.From]++
		deg[e.To]++
		if e.Kind == EdgeImports {
			adj[e.From] = append(adj[e.From], e.To)
		}
	}

	// Detect simple cycles in import edges deterministically.
	out.Cycles = findImportCycles(adj)

	// Rank file hotspots by total architectural degree (imports + handles + touches).
	type kv struct {
		id  string
		deg int
	}
	var ranked []kv
	for id, n := range g.Nodes {
		if n.Kind == NodeFile && deg[id] > 0 {
			ranked = append(ranked, kv{id: id, deg: deg[id]})
		}
	}
	sort.Slice(ranked, func(i, j int) bool {
		if ranked[i].deg != ranked[j].deg {
			return ranked[i].deg > ranked[j].deg
		}
		return ranked[i].id < ranked[j].id
	})
	for i := 0; i < len(ranked) && i < maxHotspots; i++ {
		out.Hotspots = append(out.Hotspots, ranked[i].id)
	}
	return out
}

func findImportCycles(adj map[string][]string) [][]string {
	keys := make([]string, 0, len(adj))
	for k := range adj {
		keys = append(keys, k)
	}
	sort.Strings(keys)

	state := make(map[string]int) // 0=unvisited, 1=visiting, 2=done
	var stack []string
	var cycles [][]string

	var dfs func(u string)
	dfs = func(u string) {
		state[u] = 1
		stack = append(stack, u)
		nbrs := append([]string(nil), adj[u]...)
		sort.Strings(nbrs)
		for _, v := range nbrs {
			if state[v] == 1 {
				for i := len(stack) - 1; i >= 0; i-- {
					if stack[i] == v {
						cyc := append([]string(nil), stack[i:]...)
						cycles = append(cycles, cyc)
						break
					}
				}
			} else if state[v] == 0 {
				dfs(v)
			}
		}
		stack = stack[:len(stack)-1]
		state[u] = 2
	}
	for _, k := range keys {
		if state[k] == 0 {
			dfs(k)
		}
	}
	return cycles
}

// ComputeArchitecturalImpact groups impacted nodes by distance and criticality
// across import, route (`handles`), and storage (`touches_*`) edges.
func ComputeArchitecturalImpact(g *ArchGraph, startNode string, maxDepth int) []ImpactGroup {
	if maxDepth <= 0 {
		maxDepth = 3
	}
	undir := make(map[string][]string)
	for _, e := range g.Edges {
		undir[e.From] = append(undir[e.From], e.To)
		undir[e.To] = append(undir[e.To], e.From)
	}

	dist := map[string]int{startNode: 0}
	queue := []string{startNode}
	for len(queue) > 0 {
		cur := queue[0]
		queue = queue[1:]
		if dist[cur] >= maxDepth {
			continue
		}
		for _, nxt := range undir[cur] {
			if _, seen := dist[nxt]; !seen {
				dist[nxt] = dist[cur] + 1
				queue = append(queue, nxt)
			}
		}
	}

	type gk struct {
		d    int
		crit string
	}
	buckets := make(map[gk][]string)
	for id, d := range dist {
		if d == 0 {
			continue
		}
		crit := "normal"
		if n, ok := g.Nodes[id]; ok && (n.Kind == NodeRoute || n.Kind == NodeStorage) {
			crit = "high"
		}
		buckets[gk{d: d, crit: crit}] = append(buckets[gk{d: d, crit: crit}], id)
	}

	var keys []gk
	for k := range buckets {
		keys = append(keys, k)
	}
	sort.Slice(keys, func(i, j int) bool {
		if keys[i].d != keys[j].d {
			return keys[i].d < keys[j].d
		}
		return keys[i].crit < keys[j].crit // "high" before "normal"
	})

	out := make([]ImpactGroup, 0, len(keys))
	for _, k := range keys {
		nodes := buckets[k]
		sort.Strings(nodes)
		out = append(out, ImpactGroup{Distance: k.d, Criticality: k.crit, Nodes: nodes})
	}
	return out
}
