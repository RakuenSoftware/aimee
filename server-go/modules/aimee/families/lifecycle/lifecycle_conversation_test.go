package lifecycle

import (
	"context"
	"errors"
	"testing"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

type conversationResumeRow struct{ reason string }

func (r conversationResumeRow) Scan(dest ...any) error {
	*dest[0].(*string) = "discuss"
	*dest[1].(*string) = r.reason
	return nil
}

type conversationResumeTx struct {
	db     *conversationResumeDB
	reason string
}

func (t *conversationResumeTx) Exec(context.Context, string, ...any) (store.Tag, error) {
	return store.RowsAffected(1), nil
}
func (t *conversationResumeTx) Query(context.Context, string, ...any) (store.Rows, error) {
	return nil, nil
}
func (t *conversationResumeTx) QueryRow(context.Context, string, ...any) store.Row {
	return conversationResumeRow{t.reason}
}
func (t *conversationResumeTx) Commit(context.Context) error {
	t.db.committed = true
	return nil
}
func (t *conversationResumeTx) Rollback(context.Context) error { return nil }

type conversationResumeDB struct {
	reason    string
	committed bool
}

func (d *conversationResumeDB) Exec(context.Context, string, ...any) (store.Tag, error) {
	return store.RowsAffected(0), errors.New("resume ops must run inside a transaction")
}
func (d *conversationResumeDB) Query(context.Context, string, ...any) (store.Rows, error) {
	return nil, nil
}
func (d *conversationResumeDB) QueryRow(context.Context, string, ...any) store.Row {
	return conversationResumeRow{d.reason}
}
func (d *conversationResumeDB) Begin(context.Context) (store.Tx, error) {
	return &conversationResumeTx{db: d, reason: d.reason}, nil
}

func TestOperatorResumeRechecksRunnersWithoutReleasingHumanGates(t *testing.T) {
	t.Parallel()
	for _, reason := range []string{"conversation_input", "binding_pending", "cost_limit_unsupported", "delegate_output_limit", "human_gate", "children_pending", ""} {
		t.Run(reason, func(t *testing.T) {
			db := &conversationResumeDB{reason: reason}
			status, _, err := wfeResume(context.Background(), db, []string{"wi_conversation"})
			allowed := reason == "conversation_input" || reason == "binding_pending" ||
				reason == "cost_limit_unsupported" || reason == "delegate_output_limit"
			if err != nil {
				t.Fatal(err)
			}
			if allowed {
				if status != store.StatusOK || !db.committed {
					t.Fatalf("retry refused: %d, committed=%v", status, db.committed)
				}
			} else if status != store.StatusFailed || db.committed {
				t.Fatalf("protected wait released: %d", status)
			}
		})
	}
}
