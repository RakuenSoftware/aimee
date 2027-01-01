package workspace

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"time"
)

// FileTurnSnapshot captures exact pre-turn and post-turn file state for one
// managed worktree path so safe deterministic rewind can verify no external
// conflicting edit occurred before restoring.
type FileTurnSnapshot struct {
	RelPath     string `json:"rel_path"`
	ExistedPre  bool   `json:"existed_pre"`
	PreContent  []byte `json:"-"`
	PreSHA256   string `json:"pre_sha256,omitempty"`
	ExistedPost bool   `json:"existed_post"`
	PostSHA256  string `json:"post_sha256,omitempty"`
}

// TurnChangeSet represents one completed Aimee execution turn in one managed worktree.
type TurnChangeSet struct {
	TurnID       string             `json:"turn_id"`
	SessionID    string             `json:"session_id"`
	WorktreeRoot string             `json:"worktree_root"`
	CapturedAt   time.Time          `json:"captured_at"`
	Files        []FileTurnSnapshot `json:"files"`
	Rewound      bool               `json:"rewound"`
}

// RewindReceipt records the verified result of a workspace rewind operation.
type RewindReceipt struct {
	TurnID        string    `json:"turn_id"`
	RestoredFiles int       `json:"restored_files"`
	DeletedFiles  int       `json:"deleted_files"`
	CompletedAt   time.Time `json:"completed_at"`
}

var (
	ErrRewindConflictExternalEdit = errors.New("workspace: refusing rewind — file changed externally after turn")
	ErrRewindAlreadyApplied       = errors.New("workspace: turn change set was already rewound")
)

func sha256Hex(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

// CapturePreTurn snapshots the initial state of `relPaths` before a turn mutates the worktree.
func CapturePreTurn(turnID, sessionID, worktreeRoot string, relPaths []string) (*TurnChangeSet, error) {
	cs := &TurnChangeSet{
		TurnID:       turnID,
		SessionID:    sessionID,
		WorktreeRoot: worktreeRoot,
		CapturedAt:   time.Now().UTC(),
		Files:        make([]FileTurnSnapshot, 0, len(relPaths)),
	}
	for _, rp := range relPaths {
		clean, err := normalizeRelPath(rp)
		if err != nil {
			return nil, err
		}
		full := filepath.Join(worktreeRoot, filepath.FromSlash(clean))
		snap := FileTurnSnapshot{RelPath: clean}
		if b, err := os.ReadFile(full); err == nil {
			snap.ExistedPre = true
			snap.PreContent = b
			snap.PreSHA256 = sha256Hex(b)
		} else if !errors.Is(err, os.ErrNotExist) {
			return nil, err
		}
		cs.Files = append(cs.Files, snap)
	}
	return cs, nil
}

// SealPostTurn records the expected post-turn digests after the turn finishes.
func (cs *TurnChangeSet) SealPostTurn() error {
	for i := range cs.Files {
		full := filepath.Join(cs.WorktreeRoot, filepath.FromSlash(cs.Files[i].RelPath))
		if b, err := os.ReadFile(full); err == nil {
			cs.Files[i].ExistedPost = true
			cs.Files[i].PostSHA256 = sha256Hex(b)
		} else if errors.Is(err, os.ErrNotExist) {
			cs.Files[i].ExistedPost = false
			cs.Files[i].PostSHA256 = ""
		} else {
			return err
		}
	}
	return nil
}

// Rewind verifies that every file in the worktree still matches its sealed
// post-turn digest (failing closed on any external concurrent edit) and then
// deterministically restores the exact pre-turn files.
func (cs *TurnChangeSet) Rewind() (RewindReceipt, error) {
	if cs.Rewound {
		return RewindReceipt{}, ErrRewindAlreadyApplied
	}
	// Phase 1: verify all post-turn invariants before modifying any file.
	for _, f := range cs.Files {
		full := filepath.Join(cs.WorktreeRoot, filepath.FromSlash(f.RelPath))
		b, err := os.ReadFile(full)
		if f.ExistedPost {
			if err != nil || sha256Hex(b) != f.PostSHA256 {
				return RewindReceipt{}, fmt.Errorf("%w: %s", ErrRewindConflictExternalEdit, f.RelPath)
			}
		} else {
			if err == nil {
				return RewindReceipt{}, fmt.Errorf("%w: unexpected file %s", ErrRewindConflictExternalEdit, f.RelPath)
			}
		}
	}

	// Phase 2: apply exact pre-turn restoration.
	rec := RewindReceipt{TurnID: cs.TurnID, CompletedAt: time.Now().UTC()}
	for _, f := range cs.Files {
		full := filepath.Join(cs.WorktreeRoot, filepath.FromSlash(f.RelPath))
		if f.ExistedPre {
			if err := os.MkdirAll(filepath.Dir(full), 0o755); err != nil {
				return RewindReceipt{}, err
			}
			if err := os.WriteFile(full, f.PreContent, 0o644); err != nil {
				return RewindReceipt{}, err
			}
			rec.RestoredFiles++
		} else {
			if err := os.Remove(full); err != nil && !errors.Is(err, os.ErrNotExist) {
				return RewindReceipt{}, err
			}
			rec.DeletedFiles++
		}
	}
	cs.Rewound = true
	return rec, nil
}
