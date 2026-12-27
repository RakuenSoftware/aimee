package families

import (
	"context"
	"testing"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

func TestChatlogTurnValidation(t *testing.T) {
	ctx := context.Background()

	if status, _, err := chatlogTurnAppend(ctx, nil, []string{"", "", "", "", "hello", ""}); err != nil || status != store.StatusInvalid {
		t.Fatalf("empty session_id: got (%d, %v), want StatusInvalid", status, err)
	}
	if status, _, err := chatlogTurnAppend(ctx, nil, []string{"sess-1", "", "", "", "", "reply"}); err != nil || status != store.StatusInvalid {
		t.Fatalf("empty user_text: got (%d, %v), want StatusInvalid", status, err)
	}
	if status, _, err := chatlogSessionPickIdle(ctx, nil, []string{"-5"}); err != nil || status != store.StatusInvalid {
		t.Fatalf("negative idle_secs: got (%d, %v), want StatusInvalid", status, err)
	}
	if status, _, err := chatlogSessionPickIdle(ctx, nil, []string{"not-a-number"}); err != nil || status != store.StatusInvalid {
		t.Fatalf("non-numeric idle_secs: got (%d, %v), want StatusInvalid", status, err)
	}
	if status, _, err := chatlogSessionDelete(ctx, nil, []string{""}); err != nil || status != store.StatusInvalid {
		t.Fatalf("empty delete session_id: got (%d, %v), want StatusInvalid", status, err)
	}
}
