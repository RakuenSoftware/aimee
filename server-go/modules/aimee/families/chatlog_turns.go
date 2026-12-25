package families

import (
	"context"
	"encoding/json"
	"strconv"
	"time"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

const (
	opChatlogTurnAppend      uint32 = 66
	opChatlogSessionPickIdle uint32 = 67
	opChatlogSessionDelete   uint32 = 68

	chatlogTurnTextLimit = 262144
	chatlogJSONBudget    = 700 * 1024
)

const chatlogTurnAppendSQL = `INSERT INTO chatlog_turns(session_id, project, account, principal, user_text, assistant_text)
 VALUES($1, $2, $3, $4, $5, $6)`

const chatlogSessionPickIdleSQL = `SELECT session_id
 FROM chatlog_turns
 GROUP BY session_id
 HAVING MAX(created_at) <= now() - make_interval(secs => $1::double precision)
 ORDER BY MIN(created_at) ASC
 LIMIT 1`

const chatlogSessionLoadSQL = `SELECT user_text, assistant_text, project, account, principal,
 EXTRACT(EPOCH FROM created_at)::bigint
 FROM chatlog_turns
 WHERE session_id = $1
 ORDER BY id ASC`

const chatlogSessionDeleteSQL = `DELETE FROM chatlog_turns WHERE session_id = $1`

func chatlogTurnAppend(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sessionID := f[0]
	userText := f[4]
	if sessionID == "" || len(sessionID) > 256 || userText == "" {
		return store.StatusInvalid, nil, nil
	}
	project := f[1]
	account := f[2]
	principal := f[3]
	assistantText := f[5]
	if len(userText) > chatlogTurnTextLimit {
		userText = userText[:chatlogTurnTextLimit]
	}
	if len(assistantText) > chatlogTurnTextLimit {
		assistantText = assistantText[:chatlogTurnTextLimit]
	}
	if _, err := q.Exec(ctx, chatlogTurnAppendSQL, sessionID, project, account, principal, userText, assistantText); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

type chatlogTurnRow struct {
	User      string `json:"user"`
	Assistant string `json:"assistant,omitempty"`
	Project   string `json:"project,omitempty"`
	Account   string `json:"account,omitempty"`
	Principal string `json:"principal,omitempty"`
	TS        int64  `json:"ts"`
}

func chatlogSessionPickIdle(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	idleSecs, err := strconv.Atoi(f[0])
	if err != nil || idleSecs < 0 {
		return store.StatusInvalid, nil, nil
	}
	var sessionID string
	if err := q.QueryRow(ctx, chatlogSessionPickIdleSQL, idleSecs).Scan(&sessionID); err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, nil, nil
		}
		return 0, nil, err
	}
	rows, err := q.Query(ctx, chatlogSessionLoadSQL, sessionID)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	turns := make([]chatlogTurnRow, 0, 16)
	totalBytes := 2
	for rows.Next() {
		var r chatlogTurnRow
		if err := rows.Scan(&r.User, &r.Assistant, &r.Project, &r.Account, &r.Principal, &r.TS); err != nil {
			return 0, nil, err
		}
		if r.TS <= 0 {
			r.TS = time.Now().Unix()
		}
		est := len(r.User) + len(r.Assistant) + len(r.Project) + len(r.Account) + len(r.Principal) + 96
		if totalBytes+est > chatlogJSONBudget && len(turns) > 0 {
			break
		}
		turns = append(turns, r)
		totalBytes += est
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	encoded, err := json.Marshal(turns)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{sessionID, string(encoded)}, nil
}

func chatlogSessionDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || len(f[0]) > 256 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, chatlogSessionDeleteSQL, f[0]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}
