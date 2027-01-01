package kb

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"strings"
	"sync"
)

// ResolveProjectIdentity implements the 3-tier R1 dedup key:
// (a) operator alias, (b) normalized canonical single remote URL (+ optional monorepo subtree),
// (c) local-only SHA-256(worktreeAbsPath, rootTreeSHA). Forks yield distinct IDs.
func ResolveProjectIdentity(operatorAlias, singleRemoteURL, subtreePath, worktreeAbsPath, rootTreeSHA string) string {
	if a := strings.TrimSpace(operatorAlias); a != "" {
		return "alias:" + strings.ToLower(a)
	}
	if u := normalizeRemoteURL(singleRemoteURL); u != "" {
		if sub := strings.Trim(strings.TrimSpace(subtreePath), "/"); sub != "" {
			return "remote:" + u + "::" + sub
		}
		return "remote:" + u
	}
	sum := sha256.Sum256([]byte(strings.TrimSpace(worktreeAbsPath) + "\x00" + strings.TrimSpace(rootTreeSHA)))
	return "local:" + hex.EncodeToString(sum[:16])
}

func normalizeRemoteURL(raw string) string {
	s := strings.TrimSpace(raw)
	if s == "" {
		return ""
	}
	s = strings.TrimSuffix(s, ".git")
	s = strings.TrimSuffix(s, "/")
	if strings.HasPrefix(s, "git@") {
		s = strings.TrimPrefix(s, "git@")
		s = strings.Replace(s, ":", "/", 1)
		s = "https://" + s
	}
	return strings.ToLower(s)
}

// ContentPushItem represents one pushed file or tombstone in a content-push delta.
type ContentPushItem struct {
	Path        string
	Version     uint64 // monotonic ancestry generation number (never wall clock)
	ContentHash string
	ChunkHashes []string
	Deleted     bool
}

// ContentPushDelta is a tenant-authenticated content-push batch (no caller filesystem paths).
type ContentPushDelta struct {
	TenantID   string
	ProjectID  string
	Generation uint64
	ForcePush  bool
	Items      []ContentPushItem
}

// ContentPushApplyResult reports exact chunk re-embedding and watermark statistics.
type ContentPushApplyResult struct {
	AppliedItems     int
	SkippedStale     int
	ReembeddedChunks int
	ReusedChunks     int
}

var (
	ErrPushUnauthorizedTenant = errors.New("kb: tenant is not authorized to push to project (403)")
	ErrPushStaleGeneration    = errors.New("kb: delta generation is older than project generation")
)

type storedManifestItem struct {
	Version     uint64
	ContentHash string
	ChunkHashes map[string]struct{}
	Tombstoned  bool
}

type projectManifestState struct {
	OwnerTenant string
	Generation  uint64
	Items       map[string]storedManifestItem
}

// ContentPushDeltaStore implements stateless content-push ingest with R1-R6
// guarantees: tenant isolation (403), ancestry generation ordering, force-push
// reset, per-item watermarks, tombstones, and chunk-hash diffing.
type ContentPushDeltaStore struct {
	mu       sync.Mutex
	projects map[string]*projectManifestState
}

func NewContentPushDeltaStore() *ContentPushDeltaStore {
	return &ContentPushDeltaStore{projects: make(map[string]*projectManifestState)}
}

func (s *ContentPushDeltaStore) AuthorizeProjectOwner(projectID, tenantID string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if p, ok := s.projects[projectID]; ok {
		p.OwnerTenant = tenantID
		return
	}
	s.projects[projectID] = &projectManifestState{
		OwnerTenant: tenantID,
		Items:       make(map[string]storedManifestItem),
	}
}

func (s *ContentPushDeltaStore) ApplyDelta(d ContentPushDelta) (ContentPushApplyResult, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	p, ok := s.projects[d.ProjectID]
	if !ok || p.OwnerTenant == "" || p.OwnerTenant != d.TenantID {
		return ContentPushApplyResult{}, ErrPushUnauthorizedTenant
	}
	if !d.ForcePush && d.Generation < p.Generation {
		return ContentPushApplyResult{}, ErrPushStaleGeneration
	}
	if d.ForcePush {
		p.Generation = d.Generation
		// Force-push resets affected item watermarks so stale rows never survive.
		for _, it := range d.Items {
			delete(p.Items, it.Path)
		}
	} else if d.Generation > p.Generation {
		p.Generation = d.Generation
	}

	var res ContentPushApplyResult
	for _, it := range d.Items {
		cur, exists := p.Items[it.Path]
		if exists {
			if it.Deleted && cur.Version > it.Version {
				res.SkippedStale++
				continue
			}
			if !it.Deleted && cur.Tombstoned && cur.Version >= it.Version {
				res.SkippedStale++
				continue
			}
			if !it.Deleted && cur.Version > it.Version {
				res.SkippedStale++
				continue
			}
		}

		if it.Deleted {
			p.Items[it.Path] = storedManifestItem{
				Version:    it.Version,
				Tombstoned: true,
			}
			res.AppliedItems++
			continue
		}

		// Chunk-hash diff: retry of same version/chunks re-embeds ZERO chunks.
		newChunks := make(map[string]struct{}, len(it.ChunkHashes))
		for _, ch := range it.ChunkHashes {
			newChunks[ch] = struct{}{}
			if exists && !cur.Tombstoned {
				if _, had := cur.ChunkHashes[ch]; had {
					res.ReusedChunks++
					continue
				}
			}
			res.ReembeddedChunks++
		}
		p.Items[it.Path] = storedManifestItem{
			Version:     it.Version,
			ContentHash: it.ContentHash,
			ChunkHashes: newChunks,
			Tombstoned:  false,
		}
		res.AppliedItems++
	}
	return res, nil
}

func (s *ContentPushDeltaStore) ActivePaths(tenantID, projectID string) ([]string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	p, ok := s.projects[projectID]
	if !ok || p.OwnerTenant != tenantID {
		return nil, ErrPushUnauthorizedTenant
	}
	var out []string
	for path, it := range p.Items {
		if !it.Tombstoned {
			out = append(out, path)
		}
	}
	return out, nil
}
