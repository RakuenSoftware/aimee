package runtime

import (
	"context"
	"encoding/json"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- the model catalog and its prices ---------------------------------------------------

const (
	modelCatalogIsFreshSQL = `SELECT EXISTS (
	                              SELECT 1 FROM model_catalog
	                               WHERE provider = $1
	                                 AND fetched_at > now() - make_interval(secs => $2::bigint))`

	modelCatalogGetSQL = `SELECT model, display_name, context_window, max_output, caps, deprecated
	                        FROM model_catalog WHERE provider = $1 ORDER BY model`

	// Replacing a provider's catalog is a delete and a re-insert, in one
	// transaction. There is no separate insert operation -- this is the only
	// way rows get in -- so a clear on its own would lose the catalog. Scoped
	// to one provider, so replacing one does not empty the others.
	modelCatalogReplaceSQL = `DELETE FROM model_catalog WHERE provider = $1`

	// Batch insert via jsonb_array_elements so replacing up to 512 models
	// executes in 1 bus+SQL round-trip instead of N sequential Execs.
	modelCatalogBatchInsertSQL = `INSERT INTO model_catalog
	                                  (provider, model, display_name, context_window,
	                                   max_output, caps, deprecated, fetched_at)
	                              SELECT $1,
	                                     x->>'id',
	                                     x->>'display_name',
	                                     (x->>'context_window')::bigint,
	                                     (x->>'max_output')::bigint,
	                                     (x->>'caps')::bigint,
	                                     (x->>'deprecated')::boolean,
	                                     now()
	                              FROM jsonb_array_elements($2::jsonb) AS x
	                              ON CONFLICT (provider, model) DO UPDATE SET
	                                  display_name   = EXCLUDED.display_name,
	                                  context_window = EXCLUDED.context_window,
	                                  max_output     = EXCLUDED.max_output,
	                                  caps           = EXCLUDED.caps,
	                                  deprecated     = EXCLUDED.deprecated,
	                                  fetched_at     = EXCLUDED.fetched_at`

	modelPriceGetSQL = `SELECT cost_in_per_mtok, cost_out_per_mtok
	                      FROM model_pricing WHERE model = $1`

	modelPriceSetSQL = `INSERT INTO model_pricing (model, cost_in_per_mtok, cost_out_per_mtok)
	                    VALUES ($1, $2, $3)
	                    ON CONFLICT (model) DO UPDATE SET
	                        cost_in_per_mtok  = EXCLUDED.cost_in_per_mtok,
	                        cost_out_per_mtok = EXCLUDED.cost_out_per_mtok,
	                        updated_at        = now()`

	modelPriceDeleteSQL = `DELETE FROM model_pricing WHERE model = $1`
)

func modelCatalogIsFresh(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	ttl, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok || ttl < 0 {
		return store.StatusInvalid, nil, nil
	}
	var fresh bool
	if err := q.QueryRow(ctx, modelCatalogIsFreshSQL, f[0], ttl).Scan(&fresh); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Btoa(fresh)}, nil
}

func modelCatalogGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, modelCatalogGetSQL, modelCatalogCells,
		func(scan func(...any) error) ([]string, error) {
			var model, displayName string
			var contextWindow, maxOutput, caps int64
			var deprecated bool
			if err := scan(&model, &displayName, &contextWindow, &maxOutput,
				&caps, &deprecated); err != nil {
				return nil, err
			}
			return []string{
				model, displayName, store.I64toa(contextWindow),
				store.I64toa(maxOutput), store.I64toa(caps),
				store.Btoa(deprecated),
			}, nil
		}, f[0])
}

// modelCatalogReplaceMembers is how many fields one model occupies on the wire:
// id, display_name, context_window, max_output, caps, deprecated.
const modelCatalogReplaceMembers = 6

// modelCatalogReplaceMax bounds the repeated block, matching the client's own
// cap of 512 models.
const modelCatalogReplaceMax = 512

// modelCatalogReplace takes a provider and a repeated block of models, and is
// the ONLY way rows enter this table. Its arity is variable, so the dispatch
// check cannot do the validating and it is done here: the block must divide
// evenly, or the caller has sent a truncated model and the rest would be read
// off by one.
func modelCatalogReplace(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if len(f) < 1 || f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	rest := len(f) - 1
	if rest%modelCatalogReplaceMembers != 0 {
		return store.StatusInvalid, nil, nil
	}
	count := rest / modelCatalogReplaceMembers
	if count > modelCatalogReplaceMax {
		return store.StatusInvalid, nil, nil
	}

	// Every model is parsed BEFORE anything is deleted. A model that will not
	// parse half way through would otherwise leave the provider's catalog
	// emptied and partly rewritten, which is worse than refusing outright.
	type model struct {
		ID            string `json:"id"`
		DisplayName   string `json:"display_name"`
		ContextWindow int64  `json:"context_window"`
		MaxOutput     int64  `json:"max_output"`
		Caps          int64  `json:"caps"`
		Deprecated    bool   `json:"deprecated"`
	}
	models := make([]model, 0, count)
	for i := 0; i < count; i++ {
		at := 1 + i*modelCatalogReplaceMembers
		contextWindow, okCW := store.Atoi64(f[at+2])
		maxOutput, okMO := store.Atoi64(f[at+3])
		caps, okCaps := store.Atoi64(f[at+4])
		deprecated, okDep := store.Atoi64(f[at+5])
		if f[at] == "" || !okCW || !okMO || !okCaps || !okDep ||
			contextWindow < 0 || maxOutput < 0 {
			return store.StatusInvalid, nil, nil
		}
		models = append(models, model{
			ID: f[at], DisplayName: f[at+1],
			ContextWindow: contextWindow, MaxOutput: maxOutput,
			Caps: caps, Deprecated: deprecated != 0,
		})
	}

	if _, err := q.Exec(ctx, modelCatalogReplaceSQL, f[0]); err != nil {
		return store.StatusFailed, nil, err
	}
	if len(models) > 0 {
		payload, err := json.Marshal(models)
		if err != nil {
			return store.StatusFailed, nil, err
		}
		if _, err := q.Exec(ctx, modelCatalogBatchInsertSQL, f[0], string(payload)); err != nil {
			return store.StatusFailed, nil, err
		}
	}
	return store.StatusOK, nil, nil
}

func modelPriceGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var in, out float64
	err := q.QueryRow(ctx, modelPriceGetSQL, f[0]).Scan(&in, &out)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Ftoa(in), store.Ftoa(out)}, nil
}

func modelPriceSet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	in, ok := store.Atof(f[1])
	if f[0] == "" || !ok || in < 0 {
		return store.StatusInvalid, nil, nil
	}
	out, ok := store.Atof(f[2])
	if !ok || out < 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, modelPriceSetSQL, f[0], in, out); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func modelPriceDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.TouchedOrMissing(ctx, q, modelPriceDeleteSQL, f[0])
}
