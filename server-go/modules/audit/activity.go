package audit

import (
	"encoding/base64"
	"encoding/json"
	"errors"
	"net/http"
	"sort"
	"strconv"
	"strings"
	"time"
)

// ActivityKind classifies entries in the unified /v1/audit/activity union.
type ActivityKind string

const (
	ActivityKindAction      ActivityKind = "action"
	ActivityKindOperational ActivityKind = "operational"
)

// ActivityRecord is a provenance-bearing entry in the grouped union returned by
// /v1/audit/activity.
type ActivityRecord struct {
	ID            string            `json:"id"`
	Sequence      uint64            `json:"sequence"`
	Timestamp     time.Time         `json:"timestamp"`
	Source        string            `json:"source"`
	Kind          ActivityKind      `json:"kind"`
	TenantID      string            `json:"tenant_id"`
	Actor         string            `json:"actor"`
	Action        string            `json:"action"`
	Subject       string            `json:"subject,omitempty"`
	Verdict       string            `json:"verdict"`
	PolicyRev     string            `json:"policy_rev,omitempty"`
	ProvenanceRef string            `json:"provenance_ref,omitempty"`
	CorrelationID string            `json:"correlation_id,omitempty"`
	Metadata      map[string]string `json:"metadata,omitempty"`
}

// ActivitySourceStatus explicitly reports whether each backing source was healthy,
// degraded, or unavailable so the surface never pretends an incomplete view is complete.
type ActivitySourceStatus struct {
	Name   string `json:"name"`
	Status string `json:"status"` // ok|degraded|unavailable
	Count  int    `json:"count"`
	Error  string `json:"error,omitempty"`
}

// ActivitySource supplies records from one backing audit or operational feed.
type ActivitySource interface {
	Name() string
	ListActivity(since, until time.Time) ([]ActivityRecord, error)
}

// CallerPrincipal carries the authenticated actor/tenant scope for authorization.
type CallerPrincipal struct {
	Actor    string
	TenantID string
	IsAdmin  bool
}

// ActivityQuery specifies filters, grouping, and cursor pagination.
type ActivityQuery struct {
	TenantID string
	Actor    string
	Kind     ActivityKind
	Source   string
	Verdict  string
	GroupBy  string // "", "correlation", "actor", "source"
	Since    time.Time
	Until    time.Time
	Limit    int
	Cursor   string
}

// ActivityGroup groups related activity entries while preserving deterministic order.
type ActivityGroup struct {
	Key     string           `json:"key"`
	Count   int              `json:"count"`
	Entries []ActivityRecord `json:"entries"`
}

// ActivityResponse is the stable JSON envelope for GET /v1/audit/activity.
type ActivityResponse struct {
	Complete          bool                   `json:"complete"`
	DegradedSources   []string               `json:"degraded_sources,omitempty"`
	Sources           []ActivitySourceStatus `json:"sources"`
	RetentionDays     int                    `json:"retention_days"`
	RetentionCutoffAt time.Time              `json:"retention_cutoff_at"`
	NextCursor        string                 `json:"next_cursor,omitempty"`
	Items             []ActivityRecord       `json:"items"`
	Groups            []ActivityGroup        `json:"groups,omitempty"`
}

var (
	ErrUnauthenticated = errors.New("audit: authentication required")
	ErrForbiddenScope  = errors.New("audit: caller is not authorized for requested tenant or actor scope")
	ErrInvalidCursor   = errors.New("audit: invalid pagination cursor")
)

type activityCursor struct {
	TimestampUnixNano int64  `json:"t"`
	Sequence          uint64 `json:"s"`
	Source            string `json:"src"`
	ID                string `json:"id"`
}

func encodeCursor(rec ActivityRecord) string {
	raw, _ := json.Marshal(activityCursor{
		TimestampUnixNano: rec.Timestamp.UTC().UnixNano(),
		Sequence:          rec.Sequence,
		Source:            rec.Source,
		ID:                rec.ID,
	})
	return base64.RawURLEncoding.EncodeToString(raw)
}

func decodeCursor(token string) (activityCursor, error) {
	if strings.TrimSpace(token) == "" {
		return activityCursor{}, nil
	}
	raw, err := base64.RawURLEncoding.DecodeString(token)
	if err != nil {
		return activityCursor{}, ErrInvalidCursor
	}
	var c activityCursor
	if err := json.Unmarshal(raw, &c); err != nil || c.ID == "" || c.Source == "" {
		return activityCursor{}, ErrInvalidCursor
	}
	return c, nil
}

// compareActivityDesc defines a strict total descending order so cursor
// pagination is deterministic with zero duplicates or skipped entries.
func compareActivityDesc(a, b ActivityRecord) int {
	ta, tb := a.Timestamp.UTC().UnixNano(), b.Timestamp.UTC().UnixNano()
	if ta != tb {
		if ta > tb {
			return -1
		}
		return 1
	}
	if a.Sequence != b.Sequence {
		if a.Sequence > b.Sequence {
			return -1
		}
		return 1
	}
	if a.Source != b.Source {
		if a.Source < b.Source {
			return -1
		}
		return 1
	}
	if a.ID != b.ID {
		if a.ID < b.ID {
			return -1
		}
		return 1
	}
	return 0
}

func isAfterCursorDesc(rec ActivityRecord, cur activityCursor) bool {
	anchor := ActivityRecord{
		Timestamp: time.Unix(0, cur.TimestampUnixNano).UTC(),
		Sequence:  cur.Sequence,
		Source:    cur.Source,
		ID:        cur.ID,
	}
	return compareActivityDesc(rec, anchor) > 0
}

// ActivityService serves the unified /v1/audit/activity surface across multiple
// action and operational provenance sources with explicit degradation reporting.
type ActivityService struct {
	sources       []ActivitySource
	retentionDays int
	now           func() time.Time
}

func NewActivityService(retentionDays int, sources ...ActivitySource) *ActivityService {
	if retentionDays <= 0 {
		retentionDays = 90
	}
	return &ActivityService{
		sources:       sources,
		retentionDays: retentionDays,
		now:           time.Now,
	}
}

func authorizeQuery(caller CallerPrincipal, q *ActivityQuery) error {
	if strings.TrimSpace(caller.Actor) == "" && !caller.IsAdmin {
		return ErrUnauthenticated
	}
	if caller.IsAdmin {
		return nil
	}
	if strings.TrimSpace(caller.TenantID) == "" {
		return ErrForbiddenScope
	}
	if q.TenantID != "" && q.TenantID != caller.TenantID {
		return ErrForbiddenScope
	}
	q.TenantID = caller.TenantID
	if q.Actor != "" && q.Actor != caller.Actor {
		return ErrForbiddenScope
	}
	q.Actor = caller.Actor
	return nil
}

func (s *ActivityService) Query(caller CallerPrincipal, q ActivityQuery) (ActivityResponse, error) {
	if err := authorizeQuery(caller, &q); err != nil {
		return ActivityResponse{}, err
	}
	cur, err := decodeCursor(q.Cursor)
	if err != nil {
		return ActivityResponse{}, err
	}

	limit := q.Limit
	if limit <= 0 {
		limit = 50
	}
	if limit > 500 {
		limit = 500
	}

	now := s.now().UTC()
	cutoff := now.AddDate(0, 0, -s.retentionDays)
	since := q.Since.UTC()
	if since.IsZero() || since.Before(cutoff) {
		since = cutoff
	}
	until := q.Until.UTC()

	resp := ActivityResponse{
		Complete:          true,
		Sources:           make([]ActivitySourceStatus, 0, len(s.sources)),
		RetentionDays:     s.retentionDays,
		RetentionCutoffAt: cutoff,
		Items:             []ActivityRecord{},
	}

	var merged []ActivityRecord
	for _, src := range s.sources {
		if q.Source != "" && src.Name() != q.Source {
			continue
		}
		recs, srcErr := src.ListActivity(since, until)
		if srcErr != nil {
			resp.Complete = false
			resp.DegradedSources = append(resp.DegradedSources, src.Name())
			resp.Sources = append(resp.Sources, ActivitySourceStatus{
				Name:   src.Name(),
				Status: "unavailable",
				Error:  srcErr.Error(),
			})
			continue
		}
		kept := 0
		for _, rec := range recs {
			ts := rec.Timestamp.UTC()
			if ts.Before(cutoff) || ts.Before(since) {
				continue
			}
			if !until.IsZero() && ts.After(until) {
				continue
			}
			if q.TenantID != "" && rec.TenantID != q.TenantID {
				continue
			}
			if q.Actor != "" && rec.Actor != q.Actor {
				continue
			}
			if q.Kind != "" && rec.Kind != q.Kind {
				continue
			}
			if q.Verdict != "" && rec.Verdict != q.Verdict {
				continue
			}
			if rec.Source == "" {
				rec.Source = src.Name()
			}
			merged = append(merged, rec)
			kept++
		}
		resp.Sources = append(resp.Sources, ActivitySourceStatus{
			Name:   src.Name(),
			Status: "ok",
			Count:  kept,
		})
	}

	if len(resp.Sources) == 0 {
		resp.Complete = false
	}

	sort.Slice(merged, func(i, j int) bool {
		return compareActivityDesc(merged[i], merged[j]) < 0
	})

	if q.Cursor != "" {
		filtered := merged[:0]
		for _, rec := range merged {
			if isAfterCursorDesc(rec, cur) {
				filtered = append(filtered, rec)
			}
		}
		merged = filtered
	}

	if len(merged) > limit {
		resp.Items = append(resp.Items, merged[:limit]...)
		resp.NextCursor = encodeCursor(merged[limit-1])
	} else {
		resp.Items = append(resp.Items, merged...)
	}

	if q.GroupBy != "" {
		resp.Groups = groupActivity(resp.Items, q.GroupBy)
	}
	return resp, nil
}

func groupActivity(items []ActivityRecord, by string) []ActivityGroup {
	order := make([]string, 0)
	byKey := make(map[string][]ActivityRecord)
	for _, it := range items {
		var key string
		switch by {
		case "correlation":
			key = it.CorrelationID
			if key == "" {
				key = it.ID
			}
		case "actor":
			key = it.Actor
		case "source":
			key = it.Source
		default:
			key = string(it.Kind)
		}
		if _, exists := byKey[key]; !exists {
			order = append(order, key)
		}
		byKey[key] = append(byKey[key], it)
	}
	groups := make([]ActivityGroup, 0, len(order))
	for _, k := range order {
		entries := byKey[k]
		groups = append(groups, ActivityGroup{Key: k, Count: len(entries), Entries: entries})
	}
	return groups
}

// HTTPHandler serves GET /v1/audit/activity with machine-readable JSON output.
func (s *ActivityService) HTTPHandler(principalFromReq func(*http.Request) CallerPrincipal) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		qv := r.URL.Query()
		limit, _ := strconv.Atoi(qv.Get("limit"))
		q := ActivityQuery{
			TenantID: qv.Get("tenant"),
			Actor:    qv.Get("actor"),
			Kind:     ActivityKind(qv.Get("kind")),
			Source:   qv.Get("source"),
			Verdict:  qv.Get("verdict"),
			GroupBy:  qv.Get("group_by"),
			Limit:    limit,
			Cursor:   qv.Get("cursor"),
		}
		if raw := qv.Get("since"); raw != "" {
			if parsed, err := time.Parse(time.RFC3339, raw); err == nil {
				q.Since = parsed
			}
		}
		if raw := qv.Get("until"); raw != "" {
			if parsed, err := time.Parse(time.RFC3339, raw); err == nil {
				q.Until = parsed
			}
		}

		res, err := s.Query(principalFromReq(r), q)
		w.Header().Set("Content-Type", "application/json")
		if err != nil {
			code := http.StatusInternalServerError
			switch {
			case errors.Is(err, ErrUnauthenticated):
				code = http.StatusUnauthorized
			case errors.Is(err, ErrForbiddenScope):
				code = http.StatusForbidden
			case errors.Is(err, ErrInvalidCursor):
				code = http.StatusBadRequest
			}
			w.WriteHeader(code)
			_ = json.NewEncoder(w).Encode(map[string]string{"error": err.Error()})
			return
		}
		w.WriteHeader(http.StatusOK)
		_ = json.NewEncoder(w).Encode(res)
	})
}
