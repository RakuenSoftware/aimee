package telemetry

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Eleven cells: what a run did, not the whole row. The response text, the
// hashes and the hardware profile stay in the table for anyone querying it
// directly -- a list of results is read to see outcomes, and carrying every
// response body would make it enormous.
const evalColumns = `suite, task_name, agent_name, ablation, success, turns,
                     tool_calls, tool_call_failures, rescue_recoveries, latency_ms,
                     to_char(created_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS')`

const evalCells = 11

const (
	evalInsertSQL = `INSERT INTO eval_results
	        (suite, task_name, agent_name, ablation, success, turns, tool_calls,
	         tool_call_failures, rescue_recoveries, prompt_tokens, completion_tokens,
	         latency_ms, response, error, dataset_hash, target_hash, harness_version,
	         hardware_profile, seed)
	    VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16,
	            $17, $18, $19)`

	// The tasks that had a failing run in the last week, and what the failure
	// said.
	//
	// The C wrote "SELECT DISTINCT task_name, error ... ORDER BY created_at
	// DESC", which orders by a column that is not in the DISTINCT list. SQLite
	// accepts that and picks a row arbitrarily, so "most recent first" was
	// whatever the query plan happened to produce. PostgreSQL rejects it
	// outright, which forces the question the C never answered: WHICH failure's
	// timestamp orders a task that failed more than once.
	//
	// DISTINCT ON answers it -- the most recent occurrence of each distinct
	// (task, error) -- and the outer ORDER BY then means what it says.
	evalFailedTasksSQL = `SELECT task_name, error
	                        FROM (SELECT DISTINCT ON (task_name, error)
	                                     task_name, error, created_at
	                                FROM eval_results
	                               WHERE NOT success
	                                 AND created_at > now() - interval '7 days'
	                               ORDER BY task_name, error, created_at DESC) recent
	                       ORDER BY created_at DESC, task_name
	                       LIMIT $1`

	// The tasks that had a passing run in the last week. Same correction as
	// above; this one carries no error to distinguish on.
	evalPassedTasksSQL = `SELECT task_name
	                        FROM (SELECT DISTINCT ON (task_name) task_name, created_at
	                                FROM eval_results
	                               WHERE success
	                                 AND created_at > now() - interval '7 days'
	                               ORDER BY task_name, created_at DESC) recent
	                       ORDER BY created_at DESC, task_name
	                       LIMIT $1`

	evalListSQL = `SELECT ` + evalColumns + `
	                 FROM eval_results
	                WHERE ($1 = '' OR suite = $1)
	                ORDER BY id DESC
	                LIMIT $2`
)

func evalRow(scan func(...any) error) ([]string, error) {
	var (
		turns, toolCalls, failures, rescues, latency int64
		suite, task, agent, ablation, stamp          string
		success                                      bool
	)
	if err := scan(&suite, &task, &agent, &ablation, &success, &turns,
		&toolCalls, &failures, &rescues, &latency, &stamp); err != nil {
		return nil, err
	}
	return []string{
		suite, task, agent, ablation, store.Btoa(success),
		store.I64toa(turns), store.I64toa(toolCalls),
		store.I64toa(failures), store.I64toa(rescues),
		store.I64toa(latency), stamp,
	}, nil
}

func evalResultInsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	success, ok := store.Atob(f[4])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	nums := make([]int64, 0, 8)
	for _, at := range []int{5, 6, 7, 8, 9, 10, 11, 18} {
		n, ok := store.Atoi64(f[at])
		if !ok || n < 0 {
			return store.StatusInvalid, nil, nil
		}
		nums = append(nums, n)
	}
	// A run cannot have failed more tool calls than it made. The schema
	// refuses it; refusing here names it rather than surfacing a constraint.
	if nums[2] > nums[1] {
		return store.StatusInvalid, nil, nil
	}
	harness := f[16]
	if harness == "" {
		harness = "1"
	}
	ablation := f[3]
	if ablation == "" {
		ablation = "full"
	}

	if _, err := q.Exec(ctx, evalInsertSQL,
		f[0], f[1], f[2], ablation, success,
		nums[0], nums[1], nums[2], nums[3], nums[4], nums[5], nums[6],
		f[12], f[13], f[14], f[15], harness, f[17], nums[7]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// evalFailedTasksRecent answers with each recently-failing task and its error.
func evalFailedTasksRecent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, evalFailedTasksSQL, 2, func(scan func(...any) error) ([]string, error) {
		var task, errText string
		if err := scan(&task, &errText); err != nil {
			return nil, err
		}
		return []string{task, errText}, nil
	}, max)
}

// evalPassedTasksRecent answers with each recently-passing task.
//
// A task can appear in both lists: a task that failed on Monday and passed on
// Tuesday had both a failing and a passing run this week, and both are true.
// That is the C's meaning and it is the useful one -- "what has been failing
// lately" is a different question from "what is failing now".
func evalPassedTasksRecent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, evalPassedTasksSQL, 1, func(scan func(...any) error) ([]string, error) {
		var task string
		if err := scan(&task); err != nil {
			return nil, err
		}
		return []string{task}, nil
	}, max)
}

func evalResultsList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, evalListSQL, evalCells, evalRow, f[0], max)
}
