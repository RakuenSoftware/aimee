package families

import (
	"context"

	store "github.com/JBailes/aimee/server-go/modules/aimee"
)

// Guardrail session state: one parent row per session plus six child collections.
const (
	EventGuardrailState uint32 = 11785
	StageGuardrailState uint32 = 9

	opSessionStateLoad        uint32 = 1
	opSessionStateSave        uint32 = 2
	opSessionStateDelete      uint32 = 3
	opSessionStateExists      uint32 = 4
	opSessionStateList        uint32 = 5
	opSessionStateGetSummary  uint32 = 6
	opSessionStateListExpired uint32 = 7
)

// The collection capacities, from src/modules/guardrails/guardrails.h.
//
// They are part of the WIRE, not just of the C's storage: every slot is a field
// whether or not it is used, so the frame is a fixed 387 fields and these
// numbers are what make that arithmetic come out.
const (
	maxSeenPaths  = 64
	maxWorktrees  = 16
	maxTDDWrites  = 8
	maxReadPaths  = 64
	maxFileHashes = 64
	maxAPHits     = 32
)

// Request field offsets. The save frame is sid followed by every collection and
// scalar in catalog order; the load REPLY is the same list without sid, so a
// reply offset is a request offset minus one.
const (
	offSid           = 0
	offSeenPaths     = 1
	offSeenCount     = offSeenPaths + maxSeenPaths // 65
	offSessionMode   = offSeenCount + 1            // 66
	offGuardrailMode = offSessionMode + 1          // 67
	offActiveTaskID  = offGuardrailMode + 1        // 68
	offHookCalls     = offActiveTaskID + 1         // 69
	offDirty         = offHookCalls + 1            // 70
	offWorktrees     = offDirty + 1                // 71
	offWorktreeCnt   = offWorktrees + maxWorktrees*2
	offIsDelegate    = offWorktreeCnt + 1
	offOrchEdits     = offIsDelegate + 1
	offOrchNudge     = offOrchEdits + 1
	offSkillSymbols  = offOrchNudge + 1
	offSkillWaiting  = offSkillSymbols + 1
	offSkillTDD      = offSkillWaiting + 1
	offTDDMode       = offSkillTDD + 1
	offTDDWrites     = offTDDMode + 1
	offTDDWriteCnt   = offTDDWrites + maxTDDWrites*2
	offReadPaths     = offTDDWriteCnt + 1
	offReadPathCnt   = offReadPaths + maxReadPaths
	offFileHashes    = offReadPathCnt + 1
	offFileHashCnt   = offFileHashes + maxFileHashes*2
	offAPHits        = offFileHashCnt + 1
	offAPHitCnt      = offAPHits + maxAPHits*2

	saveFields = offAPHitCnt + 1 // 387
	loadFields = saveFields - 1  // 386: the reply carries no sid
)

// sessionStateListMax bounds the two list operations.
const sessionStateListMax = 256

// Defaults the C applied when a field arrived empty. They are here rather than
// as column defaults because the module writes every column on every save, so a
// column default would never fire.
const (
	defaultSessionMode   = "implement"
	defaultGuardrailMode = "approve"
	defaultTDDMode       = "off"
)

const (
	sessionStateUpsertSQL = `INSERT INTO session_state (
	        session_id, session_mode, guardrail_mode, tdd_mode, active_task_id,
	        hook_call_count, orch_direct_edits, orch_nudge_sent,
	        skill_find_symbols_advisory_sent, skill_condition_waiting_advisory_sent,
	        skill_tdd_advisory_sent, updated_at)
	    VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, now())
	    ON CONFLICT (session_id) DO UPDATE SET
	        session_mode = EXCLUDED.session_mode,
	        guardrail_mode = EXCLUDED.guardrail_mode,
	        tdd_mode = EXCLUDED.tdd_mode,
	        active_task_id = EXCLUDED.active_task_id,
	        hook_call_count = EXCLUDED.hook_call_count,
	        orch_direct_edits = EXCLUDED.orch_direct_edits,
	        orch_nudge_sent = EXCLUDED.orch_nudge_sent,
	        skill_find_symbols_advisory_sent = EXCLUDED.skill_find_symbols_advisory_sent,
	        skill_condition_waiting_advisory_sent = EXCLUDED.skill_condition_waiting_advisory_sent,
	        skill_tdd_advisory_sent = EXCLUDED.skill_tdd_advisory_sent,
	        updated_at = now()`

	sessionStateLoadSQL = `SELECT s.session_mode, s.guardrail_mode, s.tdd_mode, s.active_task_id,
	                              s.hook_call_count, s.orch_direct_edits, s.orch_nudge_sent,
	                              s.skill_find_symbols_advisory_sent,
	                              s.skill_condition_waiting_advisory_sent,
	                              s.skill_tdd_advisory_sent,
	                              ARRAY(SELECT path FROM session_state_seen_paths
	                                     WHERE session_id = s.session_id ORDER BY seq),
	                              ARRAY(SELECT path FROM session_state_read_paths
	                                     WHERE session_id = s.session_id ORDER BY seq),
	                              wt.roots, wt.paths,
	                              tw.stems, tw.is_tests,
	                              ap.pattern_ids, ap.hits,
	                              fh.paths, fh.hashes
	                         FROM session_state s
	                         CROSS JOIN LATERAL (
	                             SELECT COALESCE(array_agg(git_root ORDER BY seq), '{}'::text[]) AS roots,
	                                    COALESCE(array_agg(worktree_path ORDER BY seq), '{}'::text[]) AS paths
	                               FROM session_state_worktrees
	                              WHERE session_id = s.session_id
	                         ) wt
	                         CROSS JOIN LATERAL (
	                             SELECT COALESCE(array_agg(stem ORDER BY seq), '{}'::text[]) AS stems,
	                                    COALESCE(array_agg(is_test ORDER BY seq), '{}'::boolean[]) AS is_tests
	                               FROM session_state_tdd_writes
	                              WHERE session_id = s.session_id
	                         ) tw
	                         CROSS JOIN LATERAL (
	                             SELECT COALESCE(array_agg(pattern_id ORDER BY pattern_id), '{}'::bigint[]) AS pattern_ids,
	                                    COALESCE(array_agg(hits ORDER BY pattern_id), '{}'::bigint[]) AS hits
	                               FROM session_state_ap_hits
	                              WHERE session_id = s.session_id
	                         ) ap
	                         CROSS JOIN LATERAL (
	                             SELECT COALESCE(array_agg(path ORDER BY path), '{}'::text[]) AS paths,
	                                    COALESCE(array_agg(content_hash ORDER BY path), '{}'::bigint[]) AS hashes
	                               FROM session_state_file_hashes
	                              WHERE session_id = s.session_id
	                         ) fh
	                        WHERE s.session_id = $1`

	sessionStateClearChildrenSQL = `WITH
	        d1 AS (DELETE FROM session_state_seen_paths WHERE session_id = $1),
	        d2 AS (DELETE FROM session_state_read_paths WHERE session_id = $1),
	        d3 AS (DELETE FROM session_state_worktrees WHERE session_id = $1),
	        d4 AS (DELETE FROM session_state_tdd_writes WHERE session_id = $1),
	        d5 AS (DELETE FROM session_state_ap_hits WHERE session_id = $1)
	    DELETE FROM session_state_file_hashes WHERE session_id = $1`

	sessionStateInsertSeenPathsSQL = `INSERT INTO session_state_seen_paths (session_id, seq, path)
	    SELECT $1, u.ord - 1, u.path
	      FROM unnest($2::text[]) WITH ORDINALITY AS u(path, ord)`

	sessionStateInsertReadPathsSQL = `INSERT INTO session_state_read_paths (session_id, seq, path)
	    SELECT $1, u.ord - 1, u.path
	      FROM unnest($2::text[]) WITH ORDINALITY AS u(path, ord)`

	sessionStateInsertWorktreesSQL = `INSERT INTO session_state_worktrees (session_id, seq, git_root, worktree_path)
	    SELECT $1, u.ord - 1, u.git_root, u.worktree_path
	      FROM unnest($2::text[], $3::text[]) WITH ORDINALITY AS u(git_root, worktree_path, ord)`

	sessionStateInsertTDDWritesSQL = `INSERT INTO session_state_tdd_writes (session_id, seq, stem, is_test)
	    SELECT $1, u.ord - 1, u.stem, u.is_test
	      FROM unnest($2::text[], $3::boolean[]) WITH ORDINALITY AS u(stem, is_test, ord)`

	sessionStateInsertAPHitsSQL = `INSERT INTO session_state_ap_hits (session_id, pattern_id, hits)
	    SELECT $1, u.pattern_id, u.hits
	      FROM unnest($2::bigint[], $3::bigint[]) AS u(pattern_id, hits)`

	sessionStateInsertFileHashesSQL = `INSERT INTO session_state_file_hashes (session_id, path, content_hash)
	    SELECT $1, u.path, u.content_hash
	      FROM unnest($2::text[], $3::bigint[]) AS u(path, content_hash)`

	sessionStateDeleteSQL = `DELETE FROM session_state WHERE session_id = $1`

	sessionStateExistsSQL = `SELECT 1 FROM session_state WHERE session_id = $1`

	sessionSummarySQL = `SELECT session_id,
	                            to_char(updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'),
	                            hook_call_count
	                       FROM session_state WHERE session_id = $1`

	sessionListSQL = `SELECT session_id,
	                         to_char(updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'),
	                         hook_call_count
	                    FROM session_state
	                   ORDER BY updated_at DESC, session_id
	                   LIMIT $1`

	// Expiry is measured against the DATABASE's clock, as it was before. The
	// caller supplies an age, not an instant, so a caller whose clock has
	// drifted cannot expire sessions early.
	sessionListExpiredSQL = `SELECT session_id FROM session_state
	                          WHERE updated_at < now() - make_interval(secs => $1)
	                          ORDER BY updated_at, session_id
	                          LIMIT $2`
)

// hashToStored and hashFromStored move a uint64 through a signed BIGINT.
//
// The wire carries content_hash unsigned (the C prints %llu and parses with
// strtoull), so values above 2^63-1 occur. BIGINT cannot hold that magnitude,
// but it holds the BITS: the conversion is exact in both directions, and the
// value is an FNV-1a hash that is only ever compared for equality.
func hashToStored(v uint64) int64   { return int64(v) }
func hashFromStored(v int64) uint64 { return uint64(v) }

// countIn reads a collection's count field and clamps it to the wire's capacity.
// A count larger than the slots that exist would otherwise read past them.
func countIn(fields []string, at, capacity int) int {
	n, ok := store.Atoi(fields[at])
	if !ok || n < 0 {
		return 0
	}
	if n > capacity {
		return capacity
	}
	return n
}

func orDefault(value, fallback string) string {
	if value == "" {
		return fallback
	}
	return value
}

// sessionStateSave is op 2: replace this session's whole state.
//
// The child collections are a SNAPSHOT, not a log, so each is cleared and
// refilled rather than merged. That is what the C did, and it is why the whole
// operation is one transaction: a session observed between the clear and the
// refill would look like it had forgotten everything.
func sessionStateSave(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sid := f[offSid]
	if sid == "" {
		return store.StatusInvalid, nil, nil
	}
	activeTaskID, okTask := store.Atoi64(f[offActiveTaskID])
	hookCalls, okHooks := store.Atoi64(f[offHookCalls])
	orchEdits, okEdits := store.Atoi64(f[offOrchEdits])
	orchNudge, okNudge := store.Atoi64(f[offOrchNudge])
	skillSymbols, okSymbols := store.Atoi64(f[offSkillSymbols])
	skillWaiting, okWaiting := store.Atoi64(f[offSkillWaiting])
	skillTDD, okTDD := store.Atoi64(f[offSkillTDD])
	if !okTask || !okHooks || !okEdits || !okNudge || !okSymbols || !okWaiting || !okTDD {
		return store.StatusInvalid, nil, nil
	}

	seenCnt := countIn(f, offSeenCount, maxSeenPaths)
	readCnt := countIn(f, offReadPathCnt, maxReadPaths)
	wtCnt := countIn(f, offWorktreeCnt, maxWorktrees)
	tddCnt := countIn(f, offTDDWriteCnt, maxTDDWrites)
	apCnt := countIn(f, offAPHitCnt, maxAPHits)
	fhCnt := countIn(f, offFileHashCnt, maxFileHashes)

	var wtRoots, wtPaths []string
	if wtCnt > 0 {
		wtRoots = make([]string, wtCnt)
		wtPaths = make([]string, wtCnt)
		for i := 0; i < wtCnt; i++ {
			wtRoots[i] = f[offWorktrees+i*2]
			wtPaths[i] = f[offWorktrees+i*2+1]
		}
	}

	var tddStems []string
	var tddIsTests []bool
	if tddCnt > 0 {
		tddStems = make([]string, tddCnt)
		tddIsTests = make([]bool, tddCnt)
		for i := 0; i < tddCnt; i++ {
			isTest, ok := store.Atoi(f[offTDDWrites+i*2+1])
			if !ok {
				return store.StatusInvalid, nil, nil
			}
			tddStems[i] = f[offTDDWrites+i*2]
			tddIsTests[i] = isTest != 0
		}
	}

	var apPatternIDs, apHits []int64
	if apCnt > 0 {
		apPatternIDs = make([]int64, apCnt)
		apHits = make([]int64, apCnt)
		for i := 0; i < apCnt; i++ {
			patternID, okID := store.Atoi64(f[offAPHits+i*2])
			hits, okHits := store.Atoi64(f[offAPHits+i*2+1])
			if !okID || !okHits {
				return store.StatusInvalid, nil, nil
			}
			apPatternIDs[i] = patternID
			apHits[i] = hits
		}
	}

	var fhPaths []string
	var fhHashes []int64
	if fhCnt > 0 {
		fhPaths = make([]string, fhCnt)
		fhHashes = make([]int64, fhCnt)
		for i := 0; i < fhCnt; i++ {
			hash, ok := store.Atou64(f[offFileHashes+i*2+1])
			if !ok {
				return store.StatusInvalid, nil, nil
			}
			fhPaths[i] = f[offFileHashes+i*2]
			fhHashes[i] = hashToStored(hash)
		}
	}

	if _, err := q.Exec(ctx, sessionStateUpsertSQL, sid,
		orDefault(f[offSessionMode], defaultSessionMode),
		orDefault(f[offGuardrailMode], defaultGuardrailMode),
		orDefault(f[offTDDMode], defaultTDDMode),
		activeTaskID, hookCalls, orchEdits, orchNudge,
		skillSymbols, skillWaiting, skillTDD); err != nil {
		return 0, nil, err
	}

	if _, err := q.Exec(ctx, sessionStateClearChildrenSQL, sid); err != nil {
		return 0, nil, err
	}

	if seenCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertSeenPathsSQL,
			sid, f[offSeenPaths:offSeenPaths+seenCnt]); err != nil {
			return 0, nil, err
		}
	}
	if readCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertReadPathsSQL,
			sid, f[offReadPaths:offReadPaths+readCnt]); err != nil {
			return 0, nil, err
		}
	}
	if wtCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertWorktreesSQL,
			sid, wtRoots, wtPaths); err != nil {
			return 0, nil, err
		}
	}
	if tddCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertTDDWritesSQL,
			sid, tddStems, tddIsTests); err != nil {
			return 0, nil, err
		}
	}
	if apCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertAPHitsSQL,
			sid, apPatternIDs, apHits); err != nil {
			return 0, nil, err
		}
	}
	if fhCnt > 0 {
		if _, err := q.Exec(ctx, sessionStateInsertFileHashesSQL,
			sid, fhPaths, fhHashes); err != nil {
			return 0, nil, err
		}
	}
	return store.StatusOK, nil, nil
}

func clampLen(n, capacity int) int {
	if n > capacity {
		return capacity
	}
	return n
}

// sessionStateLoad is op 1: the whole state, or MISSING when the session has none.
func sessionStateLoad(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sid := f[0]
	if sid == "" {
		return store.StatusInvalid, nil, nil
	}

	reply := make([]string, loadFields)
	// Every count starts at zero, and every unused slot stays empty: the frame
	// is fixed-width, so an unfilled slot is not absent, it is blank.
	zero := []int{offSeenCount, offWorktreeCnt, offTDDWriteCnt, offReadPathCnt,
		offFileHashCnt, offAPHitCnt, offDirty, offIsDelegate}
	for _, at := range zero {
		reply[at-1] = "0"
	}

	var (
		sessionMode, guardrailMode, tddMode  string
		activeTaskID, hookCalls              int64
		orchEdits, orchNudge                 int64
		skillSymbols, skillWaiting, skillTDD int64
		seenPaths, readPaths                 []string
		wtRoots, wtPaths                     []string
		tddStems                             []string
		tddIsTests                           []bool
		apPatternIDs, apHits                 []int64
		fhPaths                              []string
		fhHashes                             []int64
	)
	err := q.QueryRow(ctx, sessionStateLoadSQL, sid).Scan(
		&sessionMode, &guardrailMode, &tddMode, &activeTaskID, &hookCalls,
		&orchEdits, &orchNudge, &skillSymbols, &skillWaiting, &skillTDD,
		&seenPaths, &readPaths,
		&wtRoots, &wtPaths,
		&tddStems, &tddIsTests,
		&apPatternIDs, &apHits,
		&fhPaths, &fhHashes)
	switch {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}

	reply[offSessionMode-1] = sessionMode
	reply[offGuardrailMode-1] = guardrailMode
	reply[offTDDMode-1] = tddMode
	reply[offActiveTaskID-1] = store.I64toa(activeTaskID)
	reply[offHookCalls-1] = store.I64toa(hookCalls)
	reply[offOrchEdits-1] = store.I64toa(orchEdits)
	reply[offOrchNudge-1] = store.I64toa(orchNudge)
	reply[offSkillSymbols-1] = store.I64toa(skillSymbols)
	reply[offSkillWaiting-1] = store.I64toa(skillWaiting)
	reply[offSkillTDD-1] = store.I64toa(skillTDD)

	n := clampLen(len(seenPaths), maxSeenPaths)
	for i := 0; i < n; i++ {
		reply[offSeenPaths-1+i] = seenPaths[i]
	}
	reply[offSeenCount-1] = store.Itoa(n)

	n = clampLen(len(readPaths), maxReadPaths)
	for i := 0; i < n; i++ {
		reply[offReadPaths-1+i] = readPaths[i]
	}
	reply[offReadPathCnt-1] = store.Itoa(n)

	n = len(wtRoots)
	if len(wtPaths) < n {
		n = len(wtPaths)
	}
	n = clampLen(n, maxWorktrees)
	for i := 0; i < n; i++ {
		reply[offWorktrees-1+i*2] = wtRoots[i]
		reply[offWorktrees-1+i*2+1] = wtPaths[i]
	}
	reply[offWorktreeCnt-1] = store.Itoa(n)

	n = len(tddStems)
	if len(tddIsTests) < n {
		n = len(tddIsTests)
	}
	n = clampLen(n, maxTDDWrites)
	for i := 0; i < n; i++ {
		reply[offTDDWrites-1+i*2] = tddStems[i]
		reply[offTDDWrites-1+i*2+1] = store.Btoa(tddIsTests[i])
	}
	reply[offTDDWriteCnt-1] = store.Itoa(n)

	n = len(apPatternIDs)
	if len(apHits) < n {
		n = len(apHits)
	}
	n = clampLen(n, maxAPHits)
	for i := 0; i < n; i++ {
		reply[offAPHits-1+i*2] = store.I64toa(apPatternIDs[i])
		reply[offAPHits-1+i*2+1] = store.I64toa(apHits[i])
	}
	reply[offAPHitCnt-1] = store.Itoa(n)

	n = len(fhPaths)
	if len(fhHashes) < n {
		n = len(fhHashes)
	}
	n = clampLen(n, maxFileHashes)
	for i := 0; i < n; i++ {
		reply[offFileHashes-1+i*2] = fhPaths[i]
		reply[offFileHashes-1+i*2+1] = store.U64toa(hashFromStored(fhHashes[i]))
	}
	reply[offFileHashCnt-1] = store.Itoa(n)

	return store.StatusOK, reply, nil
}

// sessionStateDelete is op 3. The child rows go with it: every child table
// carries ON DELETE CASCADE, so one statement is the whole operation.
func sessionStateDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, sessionStateDeleteSQL, f[0]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// sessionStateExists is op 4: present or not, as a 0/1 cell. Absence is not
// MISSING here -- "is there one" was answered, and the answer was no.
func sessionStateExists(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var one int
	switch err := q.QueryRow(ctx, sessionStateExistsSQL, f[0]).Scan(&one); {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{"1"}, nil
}

// sessionStateGetSummary is op 6.
func sessionStateGetSummary(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var sid, updatedAt string
	var hookCalls int64
	switch err := q.QueryRow(ctx, sessionSummarySQL, f[0]).Scan(&sid, &updatedAt, &hookCalls); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{sid, updatedAt, store.I64toa(hookCalls)}, nil
}

// sessionStateList is op 5: recent sessions, three cells each.
func sessionStateList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > sessionStateListMax {
		return store.StatusInvalid, nil, nil
	}
	rows, err := q.Query(ctx, sessionListSQL, max)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	cells := make([]string, 0, max*3)
	for rows.Next() {
		var sid, updatedAt string
		var hookCalls int64
		if err := rows.Scan(&sid, &updatedAt, &hookCalls); err != nil {
			return 0, nil, err
		}
		cells = append(cells, sid, updatedAt, store.I64toa(hookCalls))
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// sessionStateListExpired is op 7: sessions idle for longer than a threshold.
func sessionStateListExpired(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	threshold, okThreshold := store.Atoi(f[0])
	max, okMax := store.Atoi(f[1])
	if !okThreshold || threshold < 0 || !okMax || max <= 0 || max > sessionStateListMax {
		return store.StatusInvalid, nil, nil
	}
	rows, err := q.Query(ctx, sessionListExpiredSQL, threshold, max)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	cells := make([]string, 0, max)
	for rows.Next() {
		var sid string
		if err := rows.Scan(&sid); err != nil {
			return 0, nil, err
		}
		cells = append(cells, sid)
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// GuardrailState is the family, ready to be bound to kind 11785.
var GuardrailState = store.Family{
	Name:  "guardrail_state",
	Event: EventGuardrailState,
	Stage: StageGuardrailState,
	Ops: map[uint32]store.Op{
		10:                        {Name: "governed_action_apply", Args: 3, Cells: 1, Tx: true, HostOnly: true, Run: governedActionApply},
		9:                         {Name: "session_task_projection_apply", Args: 3, Cells: 1, Tx: true, HostOnly: true, Run: sessionTaskProjectionApply},
		8:                         {Name: "session_exploration_apply", Args: 3, Cells: 1, Tx: true, HostOnly: true, Run: sessionExplorationApply},
		opSessionStateLoad:        {Name: "session_state_load", Cells: 386, Args: 1, Run: sessionStateLoad},
		opSessionStateSave:        {Name: "session_state_save", Args: saveFields, Tx: true, Run: sessionStateSave},
		opSessionStateDelete:      {Name: "session_state_delete", Args: 1, Tx: true, Run: sessionStateDelete},
		opSessionStateExists:      {Name: "session_state_exists", Args: 1, Run: sessionStateExists},
		opSessionStateList:        {Name: "session_state_list", Cells: 3, Args: 1, Run: sessionStateList},
		opSessionStateGetSummary:  {Name: "session_state_get_summary", Cells: 3, Args: 1, Run: sessionStateGetSummary},
		opSessionStateListExpired: {Name: "session_state_list_expired", Cells: 1, Args: 2, Run: sessionStateListExpired},
	},
}
