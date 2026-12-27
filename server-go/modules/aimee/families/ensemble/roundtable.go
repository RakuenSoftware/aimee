package ensemble

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// The roundtable pipeline: a run has passes, a pass has attempts, a run has
// gates.
const (
	EventRoundtable uint32 = 11788
	StageRoundtable uint32 = 12

	opRTRunCreate           uint32 = 1
	opRTRunGet              uint32 = 2
	opRTRunUpdate           uint32 = 3
	opRTRunSetState         uint32 = 4
	opRTRunCASState         uint32 = 5
	opRTRunList             uint32 = 6
	opRTRunCountActive      uint32 = 7
	opRTRunBranchOwner      uint32 = 8
	opRTPassCreate          uint32 = 9
	opRTPassGet             uint32 = 10
	opRTPassUpdate          uint32 = 11
	opRTPassLatest          uint32 = 12
	opRTPassMaxNo           uint32 = 13
	opRTPassMaxGroup        uint32 = 14
	opRTPassGroupAgg        uint32 = 15
	opRTAttemptCreate       uint32 = 16
	opRTAttemptGetByRun     uint32 = 17
	opRTAttemptCurrent      uint32 = 18
	opRTAttemptUpdate       uint32 = 19
	opRTAttemptMaxNo        uint32 = 20
	opRTAttemptSupersede    uint32 = 21
	opRTGateCreate          uint32 = 22
	opRTGateGet             uint32 = 23
	opRTGateUpdate          uint32 = 24
	opRTGateAgeExceedsHours uint32 = 25
)

const roundtableListMax = 512

// terminalStates are the run states that end a pipeline. The list, the active
// count and the branch-owner check all exclude them, so they are named once.
var terminalStates = []string{"done", "failed", "abandoned"}

// --- the four entities ----------------------------------------------------------

var RunCols = []famutil.Col{
	famutil.Num("id", false), famutil.Text("idea", true), famutil.Text("state", true), famutil.Text("phase", true),
	famutil.Text("admission_class", true), famutil.Num("schema_version", true), famutil.Text("done_bar", true),
	famutil.Text("brief", true), famutil.Text("gate_digest", true), famutil.Text("proposal_ref", true),
	famutil.Text("proposal_origin_hash", true), famutil.Text("diff_ref", true), famutil.Text("diff_origin_hash", true),
	famutil.Text("chunk_index_ref", true), famutil.Text("repo_root", true), famutil.Text("remote", true),
	famutil.Text("base_branch", true), famutil.Text("head_branch", true), famutil.Text("workspace_id", true),
	famutil.Text("workspace_provider", true), famutil.Text("worktree_path", true), famutil.Text("head_sha", true),
	famutil.Text("base_sha", true), famutil.Num("proposal_pr_number", true), famutil.Text("proposal_pr_url", true),
	famutil.Num("impl_pr_number", true), famutil.Text("impl_pr_url", true), famutil.Text("cost_scope", true),
	famutil.Text("cost_source", true), famutil.Num("cost_version", true),
	famutil.Real("proposal_phase_cost_usd", true), famutil.Real("impl_phase_cost_usd", true),
	famutil.Real("total_cost_usd", true), famutil.Num("accepted_question_count", true),
	{Name: "created_at", Kind: famutil.KStamp}, {Name: "updated_at", Kind: famutil.KStamp},
}

var PassCols = []famutil.Col{
	famutil.Num("id", false), famutil.Num("pipeline_id", false), famutil.Text("phase", false), famutil.Text("mode", false),
	famutil.Num("pass_no", false), famutil.Text("status", true), famutil.Text("artifact_hash", true),
	famutil.Num("converged", true), famutil.Num("envelope_valid", true), famutil.Num("blocking_count", true),
	famutil.Num("suggestion_count", true), famutil.Num("nit_count", true), famutil.Num("open_questions", true),
	famutil.Num("coverage_gaps", true), famutil.Num("items_round", true), famutil.Num("artifact_round", true),
	famutil.Num("best_round", true), famutil.Num("rounds_run", true), famutil.Real("cost_usd", true),
	famutil.Text("result_hash", true), famutil.Num("is_chunked", true), famutil.Num("chunk_total", true),
	famutil.Num("chunk_done", true), famutil.Num("synthesis_done", true), famutil.Num("chunk_group", true),
	famutil.Num("chunk_index", true), famutil.Num("answered_count", true), famutil.Num("chunk_offset", true),
	famutil.Num("chunk_len", true), famutil.Num("chunk_omitted", true), famutil.Num("chunk_over_budget", true),
	{Name: "created_at", Kind: famutil.KStamp}, {Name: "updated_at", Kind: famutil.KStamp},
}

var AttemptCols = []famutil.Col{
	famutil.Num("id", false), famutil.Num("pass_id", false), famutil.Num("attempt_no", false), famutil.Text("run_id", false),
	famutil.Num("is_current", true), famutil.Text("capture_status", true), famutil.Text("terminal_status", true),
	famutil.Text("parse_status", true), famutil.Num("envelope_valid", true), famutil.Num("items_truncated", true),
	famutil.Num("truncated", true), famutil.Num("degraded", true), famutil.Num("cost_capped", true),
	famutil.Num("deadline_hit", true), famutil.Num("cancelled", true), famutil.Num("lost_result", true),
	famutil.Text("result_hash", true), famutil.Text("result_snapshot", true), famutil.Real("cost_usd", true),
	famutil.Num("cost_known", true),
	{Name: "submitted_at", Kind: famutil.KStamp},
	{Name: "terminal_at", Kind: famutil.KNullStamp, Set: true},
}

var GateCols = []famutil.Col{
	famutil.Num("id", false), famutil.Num("pipeline_id", false), famutil.Num("gate_no", false),
	famutil.Text("verdict", true), famutil.Text("reason", true), famutil.Text("actor", true),
	famutil.Num("pr_number", true), famutil.Text("expected_head_sha", true), famutil.Text("merge_sha", true),
	famutil.Text("merge_executor", true), famutil.Text("merge_command", true), famutil.Text("merge_output", true),
	famutil.Num("merge_exit_code", true),
	{Name: "resolved_at", Kind: famutil.KNullStamp, Set: true},
	{Name: "created_at", Kind: famutil.KStamp},
}

// --- runs ---------------------------------------------------------------------------

func rtRunCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	err := q.QueryRow(ctx, `INSERT INTO roundtable_pipeline_runs
	        (idea, state, phase, admission_class, done_bar)
	    VALUES ($1, 'drafting', 'proposal', $2, $3)
	    RETURNING id`, f[0], f[2], f[3]).Scan(&id)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func rtRunGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(RunCols)+` FROM roundtable_pipeline_runs WHERE id = $1`,
		RunCols, id)
}

func rtRunUpdate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	args, ok := famutil.UpdateArgs(RunCols, f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	// schema_version 0 means "unset" and becomes 1, as it did in the C: a row
	// written with no version is version 1, not version 0.
	const schemaVersionArg = 4
	if v, _ := args[schemaVersionArg].(int64); v == 0 {
		args[schemaVersionArg] = int64(1)
	}
	if _, err := q.Exec(ctx, famutil.UpdateSQL("roundtable_pipeline_runs", RunCols, true),
		append(args, id)...); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func rtRunSetState(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	// The phase is optional: an empty one leaves it alone rather than blanking
	// it, which is why this is two statements and not a coalesce.
	var err error
	if f[2] == "" {
		_, err = q.Exec(ctx, `UPDATE roundtable_pipeline_runs
		                         SET state = $2, updated_at = now() WHERE id = $1`, id, f[1])
	} else {
		_, err = q.Exec(ctx, `UPDATE roundtable_pipeline_runs
		                         SET state = $2, phase = $3, updated_at = now()
		                       WHERE id = $1`, id, f[1], f[2])
	}
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// rtRunCASState is op 5: a compare-and-swap on the run's state.
//
// The expected state is in the WHERE clause, which is what makes the transition
// atomic: of two callers racing, exactly one matches and changes a row. The
// loser changes zero and is told so. A read followed by a write would let both
// pass the read.
func rtRunCASState(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 || f[1] == "" || f[2] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, `UPDATE roundtable_pipeline_runs
	                            SET state = $2, updated_at = now()
	                          WHERE id = $1 AND state = $3`, id, f[2], f[1])
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() == 0 {
		// Not an error: the run was not in the state the caller expected.
		return store.StatusFailed, nil, nil
	}
	return store.StatusOK, nil, nil
}

func rtRunList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[1])
	if !ok || max <= 0 || max > roundtableListMax {
		return store.StatusInvalid, nil, nil
	}
	list := famutil.SelectList(RunCols)
	if f[0] != "" {
		return famutil.ReadMany(ctx, q,
			`SELECT `+list+` FROM roundtable_pipeline_runs
			  WHERE state = $1 ORDER BY updated_at DESC, id DESC LIMIT $2`,
			RunCols, f[0], max)
	}
	// No filter means "everything still running".
	return famutil.ReadMany(ctx, q,
		`SELECT `+list+` FROM roundtable_pipeline_runs
		  WHERE state <> ALL($1) ORDER BY updated_at DESC, id DESC LIMIT $2`,
		RunCols, terminalStates, max)
}

func rtRunCountActive(ctx context.Context, q store.Queryer, _ []string) (uint32, []string, error) {
	return famutil.Scalar(ctx, q, `SELECT count(*) FROM roundtable_pipeline_runs
	                        WHERE admission_class = 'active' AND state <> ALL($1)`,
		terminalStates)
}

// rtRunBranchOwner is op 8: which other live run already holds this head branch.
//
// 0 means nobody, which is why it answers OK with a zero rather than MISSING:
// the caller asks this as a guard before claiming a branch.
func rtRunBranchOwner(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	exclude, ok := store.Atoi64(f[2])
	if !ok || f[1] == "" {
		return store.StatusOK, []string{"0"}, nil
	}
	var owner int64
	// The repo_root comparison is skipped when either side is blank: a run
	// recorded before repo_root existed still owns its branch.
	err := q.QueryRow(ctx, `SELECT id FROM roundtable_pipeline_runs
	                         WHERE head_branch = $1 AND id <> $2
	                           AND state <> ALL($3)
	                           AND ($4 = '' OR repo_root = '' OR repo_root = $4)
	                         ORDER BY id DESC LIMIT 1`,
		f[1], exclude, terminalStates, f[0]).Scan(&owner)
	switch {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(owner)}, nil
}

// --- passes ----------------------------------------------------------------------

func rtPassCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, okID := store.Atoi64(f[0])
	passNo, okNo := store.Atoi64(f[3])
	if !okID || pipelineID <= 0 || f[1] == "" || !okNo {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	err := q.QueryRow(ctx, `INSERT INTO roundtable_pipeline_passes
	        (pipeline_id, phase, mode, pass_no, status)
	    VALUES ($1, $2, $3, $4, $5)
	    RETURNING id`, pipelineID, f[1], f[2], passNo, f[4]).Scan(&id)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func rtPassGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(PassCols)+` FROM roundtable_pipeline_passes WHERE id = $1`,
		PassCols, id)
}

func rtPassUpdate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	args, ok := famutil.UpdateArgs(PassCols, f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, famutil.UpdateSQL("roundtable_pipeline_passes", PassCols, true),
		append(args, id)...); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func rtPassLatest(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, ok := store.Atoi64(f[0])
	if !ok || pipelineID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(PassCols)+` FROM roundtable_pipeline_passes
		  WHERE pipeline_id = $1 AND phase = $2
		  ORDER BY pass_no DESC, id DESC LIMIT 1`,
		PassCols, pipelineID, f[1])
}

func rtPassMaxNo(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, ok := store.Atoi64(f[0])
	if !ok || pipelineID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	// coalesce so a pipeline with no passes answers 0 rather than nothing: the
	// caller adds one to get the next number.
	return famutil.Scalar(ctx, q, `SELECT coalesce(max(pass_no), 0) FROM roundtable_pipeline_passes
	                        WHERE pipeline_id = $1 AND phase = $2`, pipelineID, f[1])
}

func rtPassMaxGroup(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, ok := store.Atoi64(f[0])
	if !ok || pipelineID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Scalar(ctx, q, `SELECT coalesce(max(chunk_group), 0) FROM roundtable_pipeline_passes
	                        WHERE pipeline_id = $1 AND phase = $2`, pipelineID, f[1])
}

// rtPassGroupAgg is op 15: whether a chunk group is complete.
//
// The counting rules are the interesting part and they are the C's, kept:
//
//   - A member with chunk_index < 0 is the SYNTHESIS unit -- a whole-artifact
//     check rather than a chunk -- so it is not counted in the total.
//   - A synthesis unit that omitted required spans or overflowed its budget is
//     not a complete check, so it blocks the aggregate whatever its verdict.
//   - Invalid chunks are COUNTED, not flagged: the caller reports how many.
func rtPassGroupAgg(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, okID := store.Atoi64(f[0])
	chunkGroup, okGroup := store.Atoi64(f[2])
	if !okID || pipelineID <= 0 || f[1] == "" || !okGroup || chunkGroup <= 0 {
		return store.StatusInvalid, nil, nil
	}
	rows, err := q.Query(ctx, `SELECT chunk_index, status, envelope_valid, blocking_count,
	                                  suggestion_count, chunk_omitted, chunk_over_budget
	                             FROM roundtable_pipeline_passes
	                            WHERE pipeline_id = $1 AND phase = $2 AND chunk_group = $3`,
		pipelineID, f[1], chunkGroup)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()

	var total, done, invalid, blocking, suggestions int64
	var synthesisPresent, synthesisDone int64
	for rows.Next() {
		var chunkIndex, valid, blockingCount, suggestionCount, omitted, overBudget int64
		var status string
		if err := rows.Scan(&chunkIndex, &status, &valid, &blockingCount,
			&suggestionCount, &omitted, &overBudget); err != nil {
			return 0, nil, err
		}
		captured := status == "captured" || status == "done"
		blocking += blockingCount
		suggestions += suggestionCount

		if chunkIndex < 0 {
			synthesisPresent = 1
			switch {
			case omitted > 0 || overBudget != 0:
				invalid++
			case captured && valid != 0:
				synthesisDone = 1
			case captured:
				invalid++
			}
			continue
		}
		total++
		switch {
		case captured && valid != 0:
			done++
		case captured:
			invalid++
		}
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{
		store.I64toa(total), store.I64toa(done), store.I64toa(invalid),
		store.I64toa(blocking), store.I64toa(suggestions),
		store.I64toa(synthesisPresent), store.I64toa(synthesisDone),
	}, nil
}

// --- attempts -----------------------------------------------------------------------

func rtAttemptCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	passID, okPass := store.Atoi64(f[0])
	attemptNo, okNo := store.Atoi64(f[1])
	if !okPass || passID <= 0 || !okNo {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	err := q.QueryRow(ctx, `INSERT INTO roundtable_pipeline_attempts
	        (pass_id, attempt_no, run_id, is_current, capture_status)
	    VALUES ($1, $2, $3, 1, 'pending')
	    RETURNING id`, passID, attemptNo, f[2]).Scan(&id)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func rtAttemptGetByRun(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(AttemptCols)+` FROM roundtable_pipeline_attempts
		  WHERE run_id = $1 ORDER BY id DESC LIMIT 1`,
		AttemptCols, f[0])
}

func rtAttemptCurrent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	passID, ok := store.Atoi64(f[0])
	if !ok || passID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(AttemptCols)+` FROM roundtable_pipeline_attempts
		  WHERE pass_id = $1 AND is_current = 1 ORDER BY id DESC LIMIT 1`,
		AttemptCols, passID)
}

func rtAttemptUpdate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	args, ok := famutil.UpdateArgs(AttemptCols, f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	// Attempts have no updated_at: submitted_at and terminal_at are the record.
	if _, err := q.Exec(ctx, famutil.UpdateSQL("roundtable_pipeline_attempts", AttemptCols, false),
		append(args, id)...); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func rtAttemptMaxNo(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	passID, ok := store.Atoi64(f[0])
	if !ok || passID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Scalar(ctx, q, `SELECT coalesce(max(attempt_no), 0) FROM roundtable_pipeline_attempts
	                        WHERE pass_id = $1`, passID)
}

// rtAttemptSupersede is op 21: make one attempt the only current one.
func rtAttemptSupersede(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	passID, okPass := store.Atoi64(f[0])
	keepID, okKeep := store.Atoi64(f[1])
	if !okPass || passID <= 0 || !okKeep {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, `UPDATE roundtable_pipeline_attempts SET is_current = 0
	                           WHERE pass_id = $1 AND id <> $2`, passID, keepID); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// --- gates ---------------------------------------------------------------------------

func rtGateCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, okID := store.Atoi64(f[0])
	gateNo, okNo := store.Atoi64(f[1])
	prNumber, okPR := store.Atoi64(f[2])
	if !okID || pipelineID <= 0 || !okNo || !okPR {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	err := q.QueryRow(ctx, `INSERT INTO roundtable_pipeline_gates
	        (pipeline_id, gate_no, pr_number, expected_head_sha)
	    VALUES ($1, $2, $3, $4)
	    RETURNING id`, pipelineID, gateNo, prNumber, f[3]).Scan(&id)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

// rtGateGet is op 23: the newest gate for a (pipeline, gate_no).
func rtGateGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, okID := store.Atoi64(f[0])
	gateNo, okNo := store.Atoi64(f[1])
	if !okID || pipelineID <= 0 || !okNo {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(GateCols)+` FROM roundtable_pipeline_gates
		  WHERE pipeline_id = $1 AND gate_no = $2 ORDER BY id DESC LIMIT 1`,
		GateCols, pipelineID, gateNo)
}

func rtGateUpdate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	args, ok := famutil.UpdateArgs(GateCols, f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	// Gates have no updated_at: resolved_at is the record.
	if _, err := q.Exec(ctx, famutil.UpdateSQL("roundtable_pipeline_gates", GateCols, false),
		append(args, id)...); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// rtGateAgeExceedsHours is op 25: has this gate been waiting too long.
//
// The age is measured against the DATABASE's clock. The C computed it with
// strftime arithmetic on a TEXT column; this is an interval comparison against
// a timestamp, which is the same question asked in the type system.
func rtGateAgeExceedsHours(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	pipelineID, okID := store.Atoi64(f[0])
	gateNo, okNo := store.Atoi64(f[1])
	hours, okHours := store.Atoi(f[2])
	if !okID || pipelineID <= 0 || !okNo || !okHours || hours <= 0 {
		return store.StatusOK, []string{"0"}, nil
	}
	var over bool
	err := q.QueryRow(ctx, `SELECT created_at < now() - make_interval(hours => $3)
	                          FROM roundtable_pipeline_gates
	                         WHERE pipeline_id = $1 AND gate_no = $2
	                         ORDER BY id DESC LIMIT 1`,
		pipelineID, gateNo, hours).Scan(&over)
	switch {
	case store.IsNoRows(err):
		// No gate is not an overdue gate.
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(over)}, nil
}

// Roundtable is the family, ready to be bound to kind 11788.
var Roundtable = store.Family{
	Name:  "roundtable",
	Event: EventRoundtable,
	Stage: StageRoundtable,
	Ops: map[uint32]store.Op{
		opRTRunCreate:           {Name: "roundtable_run_create", Args: 4, Tx: true, Run: rtRunCreate},
		opRTRunGet:              {Name: "roundtable_run_get", Cells: 36, Args: 1, Run: rtRunGet},
		opRTRunUpdate:           {Name: "roundtable_run_update", Args: len(RunCols), Tx: true, Run: rtRunUpdate},
		opRTRunSetState:         {Name: "roundtable_run_set_state", Args: 3, Tx: true, Run: rtRunSetState},
		opRTRunCASState:         {Name: "roundtable_run_cas_state", Args: 3, Tx: true, Run: rtRunCASState},
		opRTRunList:             {Name: "roundtable_run_list", Cells: len(RunCols), Args: 2, Run: rtRunList},
		opRTRunCountActive:      {Name: "roundtable_run_count_active", Args: 0, Run: rtRunCountActive},
		opRTRunBranchOwner:      {Name: "roundtable_run_branch_owner", Args: 3, Run: rtRunBranchOwner},
		opRTPassCreate:          {Name: "roundtable_pass_create", Args: 5, Tx: true, Run: rtPassCreate},
		opRTPassGet:             {Name: "roundtable_pass_get", Cells: 33, Args: 1, Run: rtPassGet},
		opRTPassUpdate:          {Name: "roundtable_pass_update", Args: len(PassCols), Tx: true, Run: rtPassUpdate},
		opRTPassLatest:          {Name: "roundtable_pass_latest", Cells: 33, Args: 2, Run: rtPassLatest},
		opRTPassMaxNo:           {Name: "roundtable_pass_max_no", Args: 2, Run: rtPassMaxNo},
		opRTPassMaxGroup:        {Name: "roundtable_pass_max_group", Args: 2, Run: rtPassMaxGroup},
		opRTPassGroupAgg:        {Name: "roundtable_pass_group_agg", Cells: 7, Args: 3, Run: rtPassGroupAgg},
		opRTAttemptCreate:       {Name: "roundtable_attempt_create", Args: 3, Tx: true, Run: rtAttemptCreate},
		opRTAttemptGetByRun:     {Name: "roundtable_attempt_get_by_run", Cells: 22, Args: 1, Run: rtAttemptGetByRun},
		opRTAttemptCurrent:      {Name: "roundtable_attempt_current", Cells: 22, Args: 1, Run: rtAttemptCurrent},
		opRTAttemptUpdate:       {Name: "roundtable_attempt_update", Args: len(AttemptCols), Tx: true, Run: rtAttemptUpdate},
		opRTAttemptMaxNo:        {Name: "roundtable_attempt_max_no", Args: 1, Run: rtAttemptMaxNo},
		opRTAttemptSupersede:    {Name: "roundtable_attempt_supersede_others", Args: 2, Tx: true, Run: rtAttemptSupersede},
		opRTGateCreate:          {Name: "roundtable_gate_create", Args: 4, Tx: true, Run: rtGateCreate},
		opRTGateGet:             {Name: "roundtable_gate_get", Cells: 15, Args: 2, Run: rtGateGet},
		opRTGateUpdate:          {Name: "roundtable_gate_update", Args: len(GateCols), Tx: true, Run: rtGateUpdate},
		opRTGateAgeExceedsHours: {Name: "roundtable_gate_age_exceeds_hours", Args: 3, Run: rtGateAgeExceedsHours},
	},
}
