package attribution

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"testing"
)

const base = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
const head = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

func encoded(value any) []byte { b, _ := json.Marshal(value); return b }
func issue(number int, app any) map[string]any {
	return map[string]any{"number": number, "title": "Change", "body": "Details", "performed_via_github_app": app, "pull_request": map[string]any{}}
}
func humanCommit(sha string) map[string]any {
	who := map[string]any{"name": "Operator", "email": "operator@example.com"}
	return map[string]any{"sha": sha, "commit": map[string]any{"message": "Change", "author": who, "committer": who}}
}
func fixture() map[string][]byte {
	return map[string][]byte{
		"pulls/3054":  encoded(map[string]any{"number": 3054, "base": map[string]string{"sha": base}, "head": map[string]string{"sha": head}}),
		"issues/3054": encoded(issue(3054, nil)),
		"compare/" + base + "..." + head + "?per_page=100&page=1":        encoded(map[string]any{"total_commits": 1, "commits": []any{humanCommit(head)}}),
		"commits/" + head + "/pulls?per_page=100&page=1":                 []byte(`[{"number":3054}]`),
		"commits/" + head + "/check-runs?filter=all&per_page=100&page=1": []byte(`{"total_count":0,"check_runs":[]}`),
		catalogPath: encoded([]any{issue(3054, nil)}),
	}
}
func checker(t *testing.T, data map[string][]byte) *Checker {
	t.Helper()
	get := func(_ context.Context, path string) ([]byte, error) {
		if b, ok := data[path]; ok {
			return b, nil
		}
		return nil, fmt.Errorf("unexpected/unavailable API endpoint: %s", path)
	}
	// A page's Link header is the fixture entry "link:<path>".
	return &Checker{Get: get, List: func(ctx context.Context, path string) ([]byte, string, error) {
		b, err := get(ctx, path)
		return b, string(data["link:"+path]), err
	}}
}

func TestCleanAdmissionPinsFullHead(t *testing.T) {
	t.Parallel()
	got, err := checker(t, fixture()).CheckPull(context.Background(), 3054, "")
	if got != head || err != nil {
		t.Fatalf("got %s, %v", got, err)
	}
}

func TestEmptyCommitAndReplacementCannotEraseClosedOriginal(t *testing.T) {
	t.Parallel()
	data := fixture()
	ancestor := "df8b24de887491a0c0d7882f7eb5bf1dd990eee8"
	data["compare/"+base+"..."+head+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 2, "commits": []any{humanCommit(ancestor), humanCommit(head)}})
	// Model the actual API after #3054 merged: the original #3051 is omitted.
	data["commits/"+ancestor+"/pulls?per_page=100&page=1"] = []byte(`[{"number":3054}]`)
	data["commits/"+ancestor+"/check-runs?filter=all&per_page=100&page=1"] = []byte(`{"total_count":0,"check_runs":[]}`)
	data[catalogPath] = encoded([]any{issue(3051, map[string]any{"id": 1236702, "slug": "claude"}), issue(3054, nil)})
	data["pulls/3051"] = []byte(`{"number":3051,"commits":1,"merge_commit_sha":null,"base":{"sha":"cccccccccccccccccccccccccccccccccccccccc"},"head":{"sha":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}`)
	data["compare/"+strings.Repeat("c", 40)+"..."+base+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 1, "commits": []any{humanCommit(ancestor)}})
	_, err := checker(t, data).CheckPull(context.Background(), 3054, head)
	if err == nil || !strings.Contains(err.Error(), "rejected PR #3051") {
		t.Fatalf("replacement escaped: %v", err)
	}
}

func TestOldFailureOnAncestorSurvivesSuccessOnReplacement(t *testing.T) {
	t.Parallel()
	data := fixture()
	runs := []any{}
	for i := 1; i <= 100; i++ {
		runs = append(runs, map[string]any{"id": i, "name": "no-coauthor-trailers", "status": "completed", "conclusion": "success"})
	}
	key := "commits/" + head + "/check-runs?filter=all&per_page=100&page="
	data[key+"1"] = encoded(map[string]any{"total_count": 101, "check_runs": runs})
	data[key+"2"] = []byte(`{"total_count":101,"check_runs":[{"id":101,"name":"no-coauthor-trailers","status":"completed","conclusion":"failure"}]}`)
	_, err := checker(t, data).CheckPull(context.Background(), 3054, head)
	if err == nil || !strings.Contains(err.Error(), "recorded attribution rejection") {
		t.Fatalf("failure was laundered: %v", err)
	}
}

func TestNoHistoricalSHAOrIntegrationExemption(t *testing.T) {
	t.Parallel()
	for _, sha := range []string{head, "9f327867cd62a14e50e9a41af9b871fc7792e4bd", "003255217a10a8559e47bf0b6fedeb2c0faa6cce"} {
		data := fixture()
		entry := humanCommit(sha)
		entry["commit"].(map[string]any)["message"] = "Change\n\nCo-authored-by: Anyone <anyone@example.com>"
		data["compare/"+base+"..."+head+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 1, "commits": []any{entry}})
		if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil {
			t.Fatalf("exempted %s", sha)
		}
	}
}

func TestIssueMetadataFailsClosedAndRejectsAllAttributionForms(t *testing.T) {
	t.Parallel()
	for _, app := range []any{map[string]any{"id": 1236702, "slug": "renamed"}, map[string]any{"id": 1, "slug": "claude-code"}, map[string]any{"id": 2, "slug": "unknown-new-app"}, "claude", map[string]any{"slug": "claude"}} {
		if err := CheckIssue(encoded(issue(1, app)), 1); err == nil {
			t.Fatalf("accepted app %v", app)
		}
	}
	for _, body := range []string{"Co-Authored-By: A <a@a>", " > **Co-authored-by: A <a@a>", "_Generated by [Claude Code](https://example.com)_", "Generated by Codex", "Codex-Session: https://example.com/s", "https://example.com/code/session_1", "🤖 Generated with [Claude Code](https://claude.com/claude-code)", "- Generated with Claude Code", "See https://claude.ai/code/session_0123 for the run"} {
		entry := issue(1, nil)
		entry["body"] = body
		if err := CheckIssue(encoded(entry), 1); err == nil {
			t.Fatalf("accepted %s", body)
		}
	}
	for _, field := range []string{"title", "body", "performed_via_github_app"} {
		entry := issue(1, nil)
		delete(entry, field)
		if err := CheckIssue(encoded(entry), 1); err == nil {
			t.Fatalf("accepted missing %s", field)
		}
	}
	entry := issue(1, nil)
	entry["body"] = "Reject Generated by [Claude Code] footers.\nhttps://claude.ai/docs"
	if err := CheckIssue(encoded(entry), 1); err != nil {
		t.Fatal(err)
	}
	entry["body"] = nil
	if err := CheckIssue(encoded(entry), 1); err != nil {
		t.Fatal(err)
	}
}

func TestEveryEvidenceReadIsRequired(t *testing.T) {
	t.Parallel()
	for path := range fixture() {
		t.Run(path, func(t *testing.T) {
			data := fixture()
			delete(data, path)
			if _, err := checker(t, data).CheckPull(context.Background(), 3054, head); err == nil {
				t.Fatal("unavailable evidence passed")
			}
			data[path] = []byte(`null`)
			if _, err := checker(t, data).CheckPull(context.Background(), 3054, head); err == nil {
				t.Fatal("null evidence passed")
			}
		})
	}
}

func TestRawAssistantIdentityAndMissingCommitFieldsAreRejected(t *testing.T) {
	t.Parallel()
	for _, name := range []string{"Claude", "Codex", "copilot[bot]", "aimee-wfe", ""} {
		entry := humanCommit(head)
		entry["commit"].(map[string]any)["committer"] = map[string]any{"name": name, "email": "x@example.com"}
		var c commit
		_ = json.Unmarshal(encoded(entry), &c)
		if err := c.check(); err == nil {
			t.Fatalf("accepted committer %s", name)
		}
	}
}

func TestMovedHeadAndBaseAreRejected(t *testing.T) {
	t.Parallel()
	data := fixture()
	c := checker(t, data)
	if _, err := c.CheckPull(context.Background(), 3054, base); err == nil {
		t.Fatal("accepted stale expected head")
	}
	c = checker(t, data)
	get := c.Get
	reads := 0
	c.Get = func(ctx context.Context, path string) ([]byte, error) {
		if path == "pulls/3054" {
			reads++
			if reads == 2 {
				return encoded(map[string]any{"number": 3054, "base": map[string]string{"sha": head}, "head": map[string]string{"sha": head}}), nil
			}
		}
		return get(ctx, path)
	}
	if _, err := c.CheckPull(context.Background(), 3054, head); err == nil {
		t.Fatal("accepted moved base")
	}
}

func TestPRTextIsRecheckedAfterProvenanceTraversal(t *testing.T) {
	t.Parallel()
	c := checker(t, fixture())
	get := c.Get
	reads := 0
	c.Get = func(ctx context.Context, path string) ([]byte, error) {
		if path == "issues/3054" {
			reads++
			if reads == 2 {
				changed := issue(3054, nil)
				changed["body"] = "Co-authored-by: A <a@a>"
				return encoded(changed), nil
			}
		}
		return get(ctx, path)
	}
	if _, err := c.CheckPull(context.Background(), 3054, head); err == nil || !strings.Contains(err.Error(), "title/body") {
		t.Fatalf("late attribution edit passed: %v", err)
	}
}

func TestIncomingCommitPaginationCannotHideLastTrailer(t *testing.T) {
	t.Parallel()
	data := fixture()
	entries := []any{}
	for i := 1; i <= 100; i++ {
		sha := fmt.Sprintf("%040x", i)
		entries = append(entries, humanCommit(sha))
		data["commits/"+sha+"/pulls?per_page=100&page=1"] = []byte(`[]`)
		data["commits/"+sha+"/check-runs?filter=all&per_page=100&page=1"] = []byte(`{"total_count":0,"check_runs":[]}`)
	}
	path := "compare/" + base + "..." + head + "?per_page=100&page="
	data[path+"1"] = encoded(map[string]any{"total_commits": 101, "commits": entries})
	bad := humanCommit(head)
	bad["commit"].(map[string]any)["message"] = "Fix\nCo-authored-by: A <a@a>"
	data[path+"2"] = encoded(map[string]any{"total_commits": 101, "commits": []any{bad}})
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil || !strings.Contains(err.Error(), "trailer") {
		t.Fatalf("last commit escaped: %v", err)
	}
	delete(data, path+"2")
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("missing commit page passed")
	}
}

func TestClosedOriginalOnLaterCatalogPageCannotBeHidden(t *testing.T) {
	t.Parallel()
	data := fixture()
	issues := []any{}
	for i := 1; i <= 100; i++ {
		issues = append(issues, issue(i, nil))
	}
	next := catalogPath + "&after=Y3Vyc29yOnYyOpLPAAAB%2Bw%3D%3D"
	data[catalogPath] = encoded(issues)
	data["link:"+catalogPath] = []byte(`<https://api.github.com/repositories/1/issues?per_page=100&after=Y3Vyc29yOnYyOpLPAAAB%2Bw%3D%3D>; rel="next"`)
	data[next] = encoded([]any{issue(3051, map[string]any{"id": 1236702, "slug": "claude"})})
	data["link:"+next] = []byte(`<https://api.github.com/repositories/1/issues?per_page=100&before=x>; rel="prev"`)
	data["pulls/3051"] = []byte(`{"number":3051,"commits":1,"merge_commit_sha":null,"base":{"sha":"cccccccccccccccccccccccccccccccccccccccc"},"head":{"sha":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}`)
	data["compare/"+strings.Repeat("c", 40)+"..."+base+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 1, "commits": []any{humanCommit(head)}})
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil || !strings.Contains(err.Error(), "rejected PR #3051") {
		t.Fatalf("later original escaped: %v", err)
	}
	delete(data, next)
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("missing catalog page passed")
	}
	// A full page whose Link header was lost is not the end of the catalog.
	delete(data, "link:"+catalogPath)
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil || !strings.Contains(err.Error(), "named no next page") {
		t.Fatalf("a lost Link header ended the catalog: %v", err)
	}
}

func TestNextCursorTakesOnlyTheCursorOfTheNextLink(t *testing.T) {
	t.Parallel()
	for link, want := range map[string]string{
		`<https://api.github.com/repositories/9/issues?page=2&after=abc%3D>; rel="next", <https://x/?before=z>; rel="prev"`: "abc=",
		`<https://x/?before=z>; rel="prev", <https://evil.example/elsewhere?after=c2>;rel="next"`:                           "c2",
		`<https://x/?before=z>; rel="prev"`: "",
		``:                                  "",
	} {
		if got := nextCursor(link); got != want {
			t.Errorf("nextCursor(%q) = %q, want %q", link, got, want)
		}
	}
}

func TestACatalogWithoutACursoredListingIsRefused(t *testing.T) {
	t.Parallel()
	c := checker(t, fixture())
	c.List = nil
	if err := c.CheckRange(context.Background(), base, head); err == nil || !strings.Contains(err.Error(), "cursor-paged") {
		t.Fatalf("catalog walked without a cursor: %v", err)
	}
}

func TestIncompleteRejectedPRInventoryIsNotPermissionToSkip(t *testing.T) {
	t.Parallel()
	for _, reply := range []string{`{"number":3051}`, `{"number":3051,"commits":3000}`, `{"number":3051,"commits":2}`} {
		data := fixture()
		data[catalogPath] = encoded([]any{issue(3051, map[string]any{"id": 1236702, "slug": "claude"})})
		data["pulls/3051"] = []byte(reply)
		data["pulls/3051/commits?per_page=100&page=1"] = []byte(`[]`)
		if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil {
			t.Fatalf("incomplete inventory passed: %s", reply)
		}
	}
}

func TestIntermediateSquashCannotEraseOriginalOpeningAttribution(t *testing.T) {
	t.Parallel()
	data := fixture()
	data[catalogPath] = encoded([]any{issue(3051, map[string]any{"id": 1236702, "slug": "claude"})})
	data["pulls/3051"] = encoded(map[string]any{"number": 3051, "commits": 1, "merge_commit_sha": head, "head": map[string]string{"sha": base}, "base": map[string]string{"sha": strings.Repeat("c", 40)}})
	if err := checker(t, data).CheckRange(context.Background(), base, head); err == nil || !strings.Contains(err.Error(), "merge result belongs to rejected PR #3051") {
		t.Fatalf("squashed provenance escaped: %v", err)
	}
}

func TestRejectedPRWith322CommitsUsesCompleteComparison(t *testing.T) {
	t.Parallel()
	data := map[string][]byte{}
	originalBase, originalHead := strings.Repeat("c", 40), strings.Repeat("d", 40)
	data["pulls/2997"] = encoded(map[string]any{"number": 2997, "commits": 322, "merge_commit_sha": nil, "base": map[string]string{"sha": originalBase}, "head": map[string]string{"sha": originalHead}})
	path := "compare/" + originalBase + "..." + originalHead + "?per_page=100&page="
	for page := 1; page <= 4; page++ {
		entries := []any{}
		for i := (page-1)*100 + 1; i <= page*100 && i <= 322; i++ {
			entries = append(entries, map[string]string{"sha": fmt.Sprintf("%040x", i)})
		}
		data[path+fmt.Sprint(page)] = encoded(map[string]any{"total_commits": 322, "commits": entries})
	}
	reason := fmt.Errorf("opening app attribution")
	if err := checker(t, data).rejectedPull(context.Background(), 2997, map[string]bool{head: true}, reason); err != nil {
		t.Fatalf("complete unrelated inventory failed: %v", err)
	}
	data[path+"4"] = encoded(map[string]any{"total_commits": 322, "commits": append([]any{map[string]string{"sha": head}}, func() []any {
		entries := []any{}
		for i := 302; i <= 322; i++ {
			entries = append(entries, map[string]string{"sha": fmt.Sprintf("%040x", i)})
		}
		return entries
	}()...)})
	if err := checker(t, data).rejectedPull(context.Background(), 2997, map[string]bool{head: true}, reason); err == nil || !strings.Contains(err.Error(), "rejected PR #2997") {
		t.Fatalf("commit past 250 escaped: %v", err)
	}
}

func TestNewBranchUsesImmutableDefaultMergeBase(t *testing.T) {
	t.Parallel()
	data := fixture()
	defaultHead := strings.Repeat("c", 40)
	data["commits/main"] = encoded(map[string]any{"sha": defaultHead})
	data["compare/"+defaultHead+"..."+head] = encoded(map[string]any{"merge_base_commit": map[string]string{"sha": base}})
	c := checker(t, data)
	got, err := c.PushBase(context.Background(), strings.Repeat("0", 40), head, "main", "refs/heads/new", true)
	if err != nil || got != base {
		t.Fatalf("base=%q error=%v", got, err)
	}
	if err := c.CheckRange(context.Background(), got, head); err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		before, ref string
		created     bool
	}{{"bad", "refs/heads/new", true}, {strings.Repeat("0", 40), "refs/heads/main", true}, {strings.Repeat("0", 40), "refs/heads/new", false}, {strings.Repeat("0", 40), "", true}, {strings.Repeat("0", 40), "refs/tags/new", true}} {
		if _, err := c.PushBase(context.Background(), tc.before, head, "main", tc.ref, tc.created); err == nil {
			t.Fatal("unverifiable creation admitted", tc)
		}
	}
	got, err = c.PushBase(context.Background(), base, head, "", "", false)
	if err != nil || got != base {
		t.Fatalf("ordinary push changed: %q %v", got, err)
	}
	data["commits/main"] = []byte(`{"sha":"main"}`)
	if _, err := c.PushBase(context.Background(), strings.Repeat("0", 40), head, "main", "refs/heads/new", true); err == nil {
		t.Fatal("mutable default ref accepted")
	}
}
func executionFixture() map[string][]byte {
	data := fixture()
	data["commits/"+head+"/check-runs?filter=all&per_page=100&page=1"] = []byte(`{"total_count":1,"check_runs":[{"id":77,"name":"no-coauthor-trailers","status":"completed","conclusion":"failure"}]}`)
	data["check-runs/77"] = encoded(map[string]any{"id": 77, "head_sha": head, "name": "no-coauthor-trailers", "app": map[string]string{"slug": "github-actions"}})
	data["actions/jobs/77"] = encoded(map[string]any{"id": 77, "run_id": 88, "run_attempt": 1, "head_sha": head, "check_run_url": "https://api.github.com/repos/owner/repo/check-runs/77", "name": "no-coauthor-trailers", "status": "completed", "conclusion": "failure"})
	data["actions/runs/88"] = encoded(map[string]any{"id": 88, "head_sha": head, "event": "push", "path": ".github/workflows/attribution.yml", "repository": map[string]string{"full_name": "owner/repo"}})
	data["check-runs/77/annotations?per_page=100&page=1"] = []byte(`[]`)
	data["actions/jobs/77/logs"] = []byte("2026-10-27T19:23:01.8923689Z attribution denied after 0s : attribution requires full nonzero base/head SHAs\n")
	return data
}
func TestHistoricalInputFailureIsNotContentDenial(t *testing.T) {
	t.Parallel()
	data := executionFixture()
	c := checker(t, data)
	c.Repository = "owner/repo"
	if err := c.CheckRange(context.Background(), base, head); err != nil {
		t.Fatal(err)
	}
	data["actions/jobs/77/logs"] = []byte("2026-10-26T16:29:16.5758459Z attribution denied after 14.557s : PR #3030 carries GitHub app attribution: chatgpt-codex-connector\n")
	if err := c.CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("actual historical app denial erased")
	}
}
func TestHistoricalExecutionEvidenceFailsClosed(t *testing.T) {
	t.Parallel()
	for _, key := range []string{"check-runs/77", "actions/jobs/77", "actions/runs/88", "check-runs/77/annotations?per_page=100&page=1", "actions/jobs/77/logs"} {
		t.Run(key, func(t *testing.T) {
			data := executionFixture()
			data[key] = []byte(`{}`)
			c := checker(t, data)
			c.Repository = "owner/repo"
			if err := c.CheckRange(context.Background(), base, head); err == nil {
				t.Fatal("incomplete evidence ignored")
			}
		})
	}
	for _, change := range []struct {
		key, field string
		value      any
	}{{"actions/jobs/77", "head_sha", base}, {"actions/jobs/77", "check_run_url", "https://api.github.com/repos/other/repo/check-runs/77"}, {"actions/runs/88", "event", "pull_request"}, {"check-runs/77", "app", map[string]string{"slug": "other"}}} {
		data := executionFixture()
		var obj map[string]any
		json.Unmarshal(data[change.key], &obj)
		obj[change.field] = change.value
		data[change.key] = encoded(obj)
		c := checker(t, data)
		c.Repository = "owner/repo"
		if err := c.CheckRange(context.Background(), base, head); err == nil {
			t.Fatal("mismatched identity ignored", change)
		}
	}
}
func TestVersionedExecutionVerdictRequiresExactBinding(t *testing.T) {
	t.Parallel()
	v := Verdict{Version: 1, Repository: "owner/repo", HeadSHA: head, BaseSHA: base, RunID: 88, RunAttempt: 1, Event: "push", Outcome: "execution_error", Code: "api_read"}
	for _, mutate := range []func(*Verdict){func(*Verdict) {}, func(v *Verdict) { v.HeadSHA = base }, func(v *Verdict) { v.RunID = 99 }, func(v *Verdict) { v.Outcome = "denied" }, func(v *Verdict) { v.Code = "unknown" }} {
		data := executionFixture()
		copy := v
		mutate(&copy)
		data["check-runs/77/annotations?per_page=100&page=1"] = encoded([]any{map[string]any{"title": VerdictTitle, "message": string(encoded(copy))}})
		delete(data, "actions/jobs/77/logs")
		c := checker(t, data)
		c.Repository = "owner/repo"
		err := c.CheckRange(context.Background(), base, head)
		if (err == nil) != (copy == v) {
			t.Fatalf("verdict=%+v error=%v", copy, err)
		}
	}
}

func TestExplicitHistoricalSubjectAlreadyInAcceptedBase(t *testing.T) {
	t.Parallel()
	data := executionFixture()
	oldHead := strings.Repeat("c", 40)
	merge := strings.Repeat("d", 40)
	oldBase := strings.Repeat("e", 40)
	data["actions/jobs/77/logs"] = []byte("2026-10-26T16:29:16.5758459Z attribution denied after 14.557s : PR #3030 carries GitHub app attribution: chatgpt-codex-connector\n")
	data["issues/3030"] = encoded(issue(3030, map[string]any{"id": 123, "slug": "chatgpt-codex-connector"}))
	data["pulls/3030"] = encoded(map[string]any{"number": 3030, "merged": true, "state": "closed", "commits": 1, "merge_commit_sha": merge, "base": map[string]string{"sha": oldBase}, "head": map[string]string{"sha": oldHead}})
	data[catalogPath] = encoded([]any{issue(3054, nil), issue(3030, map[string]any{"id": 123, "slug": "chatgpt-codex-connector"})})
	data["compare/"+oldBase+"..."+oldHead+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 1, "commits": []any{map[string]string{"sha": oldHead}}})
	keys := []string{}
	for _, pair := range [][2]string{{oldHead, merge}, {merge, head}, {oldHead, base}, {merge, base}} {
		key := "compare/" + pair[0] + "..." + pair[1]
		keys = append(keys, key)
		data[key] = encoded(map[string]any{"status": "ahead", "base_commit": map[string]string{"sha": pair[0]}, "merge_base_commit": map[string]string{"sha": pair[0]}})
	}
	c := checker(t, data)
	c.Repository = "owner/repo"
	if err := c.CheckRange(context.Background(), base, head); err != nil {
		t.Fatal("clean new range still tainted", err)
	}
	// Preserve the actual denial; it was not relabelled a policy success.
	if err := CheckIssue(data["issues/3030"], 3030); err == nil {
		t.Fatal("original denial erased")
	}
	for _, key := range keys {
		saved := data[key]
		data[key] = []byte(`{"status":"diverged"}`)
		if err := c.CheckRange(context.Background(), base, head); err == nil {
			t.Fatal("incomplete ancestry admitted", key)
		}
		data[key] = saved
	}
	// Moving the denied subject into the current range must still be rejected.
	data["compare/"+base+"..."+head+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 2, "commits": []any{humanCommit(oldHead), humanCommit(head)}})
	data["commits/"+oldHead+"/pulls?per_page=100&page=1"] = []byte(`[{"number":3030}]`)
	if err := c.CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("actual incoming denied subject admitted")
	}
}
func TestVerdictRejectsAmbiguousSchema(t *testing.T) {
	t.Parallel()
	v := Verdict{Version: 1, Repository: "owner/repo", HeadSHA: head, BaseSHA: base, RunID: 88, RunAttempt: 1, Event: "push", Outcome: "execution_error", Code: "api_read"}
	good := string(encoded(v))
	for _, bad := range []string{strings.TrimSuffix(good, "}") + `,"code":"api_read"}`, strings.TrimSuffix(good, "}") + `,"unknown":true}`, good + good, `{"version":1}`, strings.Replace(good, `"run_id":88`, `"run_id":"88"`, 1)} {
		if decodeVerdict(bad, new(Verdict)) {
			t.Fatal("ambiguous verdict accepted", bad)
		}
	}
}

func TestHistoricalEvidenceTransportErrorIsNotContentVerdict(t *testing.T) {
	t.Parallel()
	data := executionFixture()
	c := checker(t, data)
	c.Repository = "owner/repo"
	read := c.Get
	c.Get = func(ctx context.Context, path string) ([]byte, error) {
		if path == "check-runs/77" {
			return nil, &ExecutionError{Code: "api_read", Message: "temporary unavailable"}
		}
		return read(ctx, path)
	}
	err := c.CheckRange(context.Background(), base, head)
	var execution *ExecutionError
	if err == nil || !errors.As(err, &execution) || execution.Code != "api_read" {
		t.Fatalf("evidence read failure tainted content: %v", err)
	}
}

func TestRecordedFailureChainRetainsOriginalSubjectAndRejectsCycles(t *testing.T) {
	t.Parallel()
	data := executionFixture()
	for _, pair := range [][2]string{{"check-runs/77", "check-runs/66"}, {"actions/jobs/77", "actions/jobs/66"}, {"actions/runs/88", "actions/runs/89"}} {
		data[pair[1]] = []byte(strings.ReplaceAll(strings.ReplaceAll(string(data[pair[0]]), "77", "66"), "88", "89"))
	}
	data["check-runs/66/annotations?per_page=100&page=1"] = []byte(`[]`)
	data["actions/jobs/66/logs"] = data["actions/jobs/77/logs"]
	data["actions/jobs/77/logs"] = []byte("2026-10-27T19:24:42.5655881Z attribution denied after 1.927s : commit " + head + " has a recorded attribution rejection (check 66)\n")
	data["commits/"+head+"/check-runs?filter=all&per_page=100&page=1"] = []byte(`{"total_count":2,"check_runs":[{"id":77,"name":"no-coauthor-trailers","status":"completed","conclusion":"failure"},{"id":66,"name":"no-coauthor-trailers","status":"completed","conclusion":"failure"}]}`)
	c := checker(t, data)
	c.Repository = "owner/repo"
	if err := c.CheckRange(context.Background(), base, head); err != nil {
		t.Fatal("input failure cascade became content deny", err)
	}
	data["actions/jobs/66/logs"] = []byte("2026-10-27T19:24:42.5655881Z attribution denied after 1.927s : commit " + head + " has a recorded attribution rejection (check 77)\n")
	if err := c.CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("evidence cycle admitted")
	}
	data["actions/jobs/66/logs"] = []byte("2026-10-26T16:29:16.5758459Z attribution denied after 14.557s : PR #3030 carries GitHub app attribution: chatgpt-codex-connector\n")
	if err := c.CheckRange(context.Background(), base, head); err == nil {
		t.Fatal("genuine unknown-scope rejection erased by cascade")
	}
}

func TestConcurrentEvidenceNeverRelabelsObservedDenialAsExecution(t *testing.T) {
	t.Parallel()
	transient := &ExecutionError{Code: "api_read", Message: "temporary unavailable"}
	denied := fmt.Errorf("incoming commit belongs to rejected PR #3030")
	for _, observed := range [][]error{{transient, denied}, {denied, transient}} {
		failures := make(chan error, len(observed))
		for _, err := range observed {
			failures <- err
		}
		close(failures)
		if got := catalogFailure(failures); got != denied {
			t.Fatalf("observed violation was hidden by execution race: %v", got)
		}
	}
	failures := make(chan error, 1)
	failures <- transient
	close(failures)
	if got := catalogFailure(failures); got != transient {
		t.Fatalf("execution-only failure changed: %v", got)
	}
}

func TestApproved3030BadgeIsExactAndDoesNotWaiveContent(t *testing.T) {
	t.Parallel()
	raw := encoded(issue(3030, map[string]any{"id": 1144995, "slug": "chatgpt-codex-connector"}))
	pull := map[string]any{"number": 3030, "merged": true, "state": "closed", "merge_commit_sha": "c6e933b923a67249673980cb1674f37aaf1bdb17", "head": map[string]string{"sha": "5229e17d3beec898e93eea81df1c069eac97c9a0"}}
	data := map[string][]byte{"pulls/3030": encoded(pull)}
	c := checker(t, data)
	c.Repository = "RakuenSoftware/aimee"
	if err := c.checkIssue(context.Background(), raw, 3030); err != nil {
		t.Fatal(err)
	}
	if CheckIssue(raw, 3030) == nil {
		t.Fatal("raw provenance erased")
	}
	for _, field := range []string{"number", "merged", "state", "merge_commit_sha", "head"} {
		saved := pull[field]
		delete(pull, field)
		data["pulls/3030"] = encoded(pull)
		if c.checkIssue(context.Background(), raw, 3030) == nil {
			t.Fatal("accepted incomplete pull", field)
		}
		pull[field] = saved
	}
	data["pulls/3030"] = encoded(pull)
	for _, repo := range []string{"", "owner/repo"} {
		c.Repository = repo
		if c.checkIssue(context.Background(), raw, 3030) == nil {
			t.Fatal("cross-repository exemption")
		}
	}
	c.Repository = "RakuenSoftware/aimee"
	for _, mutate := range []func(map[string]any){
		func(i map[string]any) { i["performed_via_github_app"] = nil },
		func(i map[string]any) { i["body"] = "Co-authored-by: Assistant <bot@example.com>" },
		func(i map[string]any) { i["title"] = "Generated by Codex" },
		func(i map[string]any) {
			i["performed_via_github_app"] = map[string]any{"id": 1144996, "slug": "chatgpt-codex-connector"}
		},
		func(i map[string]any) {
			i["performed_via_github_app"] = map[string]any{"id": 1144995, "slug": "renamed"}
		},
	} {
		i := issue(3030, map[string]any{"id": 1144995, "slug": "chatgpt-codex-connector"})
		mutate(i)
		if c.checkIssue(context.Background(), encoded(i), 3030) == nil {
			t.Fatal("broadened exception")
		}
	}
	for _, field := range []string{"merge_commit_sha", "head"} {
		saved := pull[field]
		if field == "head" {
			pull[field] = map[string]string{"sha": head}
		} else {
			pull[field] = head
		}
		data["pulls/3030"] = encoded(pull)
		if c.checkIssue(context.Background(), raw, 3030) == nil {
			t.Fatal("changed immutable identity admitted", field)
		}
		pull[field] = saved
	}
	data["pulls/3030"] = encoded(pull)
	other := encoded(issue(3031, map[string]any{"id": 1144995, "slug": "chatgpt-codex-connector"}))
	if c.checkIssue(context.Background(), other, 3031) == nil {
		t.Fatal("other PR exempted")
	}
	// Even the approved PR's actual commit identities/trailers remain checked.
	entry := humanCommit("5229e17d3beec898e93eea81df1c069eac97c9a0")
	entry["commit"].(map[string]any)["message"] = "Change\n\nCo-authored-by: Assistant <a@example.com>"
	var parsed commit
	if json.Unmarshal(encoded(entry), &parsed) != nil || parsed.check() == nil {
		t.Fatal("commit trailer waived")
	}

	delete(data, "pulls/3030")
	if c.checkIssue(context.Background(), raw, 3030) == nil {
		t.Fatal("API failure admitted")
	}
}

func TestAllApprovedHistoricalBadgesRemainPinned(t *testing.T) {
	t.Parallel()
	for number, approved := range approvedHistoricalPulls {
		t.Run(fmt.Sprint(number), func(t *testing.T) {
			raw := encoded(issue(number, map[string]any{"id": approved.appID, "slug": approved.app}))
			pull := map[string]any{"number": number, "merged": approved.merged, "state": "closed", "merge_commit_sha": approved.merge, "head": map[string]string{"sha": approved.head}}
			key := fmt.Sprintf("pulls/%d", number)
			data := map[string][]byte{key: encoded(pull)}
			c := checker(t, data)
			c.Repository = "RakuenSoftware/aimee"
			if c.checkIssue(context.Background(), raw, number) != nil {
				t.Fatal("approved historical badge denied")
			}
			for _, field := range []string{"merged", "state", "head", "merge_commit_sha"} {
				saved := pull[field]
				delete(pull, field)
				data[key] = encoded(pull)
				if c.checkIssue(context.Background(), raw, number) == nil {
					t.Fatal("missing immutable metadata allowed", field)
				}
				pull[field] = saved
			}
			pull["state"] = "open"
			data[key] = encoded(pull)
			if c.checkIssue(context.Background(), raw, number) == nil {
				t.Fatal("reopened PR allowed")
			}
		})
	}
}

func TestHistoricalCommitIdentityExceptionNeverWaivesTrailers(t *testing.T) {
	t.Parallel()
	for sha, approved := range approvedHistoricalCommits {
		t.Run(sha, func(t *testing.T) {
			entry := humanCommit(sha)
			who := map[string]any{"name": approved.name, "email": approved.email}
			entry["commit"].(map[string]any)["author"] = who
			entry["commit"].(map[string]any)["committer"] = who
			var parsed commit
			json.Unmarshal(encoded(entry), &parsed)
			c := &Checker{Repository: "RakuenSoftware/aimee"}
			if parsed.check() == nil || c.checkCommit(parsed) != nil {
				t.Fatal("exact historical identity not scoped")
			}
			for _, repo := range []string{"", "owner/repo"} {
				c.Repository = repo
				if c.checkCommit(parsed) == nil {
					t.Fatal("cross-repository exemption")
				}
			}
			c.Repository = "RakuenSoftware/aimee"
			parsed.SHA = head
			if c.checkCommit(parsed) == nil {
				t.Fatal("different commit allowed")
			}
			parsed.SHA = sha
			message := "Change\n\nCo-authored-by: Assistant <a@example.com>"
			parsed.Commit.Message = &message
			if c.checkCommit(parsed) == nil {
				t.Fatal("message trailer waived")
			}
			clean := "Change"
			parsed.Commit.Message = &clean
			changed := "different@example.invalid"
			parsed.Commit.Author.Email = &changed
			if c.checkCommit(parsed) == nil {
				t.Fatal("changed historical identity allowed")
			}
			humanName, humanEmail := "Operator", "operator@example.com"
			parsed.Commit.Author = &identity{Name: &humanName, Email: &humanEmail}
			parsed.Commit.Committer = &identity{Name: &humanName, Email: &humanEmail}
			if parsed.check() != nil || c.checkCommit(parsed) == nil {
				t.Fatal("changed human identity bypassed the historical pin")
			}

		})
	}
}

func TestApprovedLegacyShellBadgeFailureRequiresCompleteEvidence(t *testing.T) {
	t.Parallel()
	data := executionFixture()
	for key, value := range data {
		data[key] = []byte(strings.ReplaceAll(string(value), "owner/repo", "RakuenSoftware/aimee"))
	}
	var run map[string]any
	json.Unmarshal(data["actions/runs/88"], &run)
	run["path"] = ".github/workflows/ci.yml"
	data["actions/runs/88"] = encoded(run)
	var job map[string]any
	json.Unmarshal(data["actions/jobs/77"], &job)
	job["steps"] = []any{map[string]string{"name": "Reject AI author and committer identities in new commits", "conclusion": "success"}, map[string]string{"name": "Reject AI co-authorship trailers in new commits", "conclusion": "success"}}
	data["actions/jobs/77"] = encoded(job)
	approved := approvedHistoricalPulls[3036]
	data["issues/3036"] = encoded(issue(3036, map[string]any{"id": approved.appID, "slug": approved.app}))
	data["pulls/3036"] = encoded(map[string]any{"number": 3036, "merged": false, "state": "closed", "merge_commit_sha": approved.merge, "head": map[string]string{"sha": approved.head}})
	pairs := [][2]string{{head, "582fa11b4e7bc55322c770d76b6aef13ad58d0aa"}, {approved.head, head}}
	for _, pair := range pairs {
		data["compare/"+pair[0]+"..."+pair[1]] = encoded(map[string]any{"status": "ahead", "base_commit": map[string]string{"sha": pair[0]}, "merge_base_commit": map[string]string{"sha": pair[0]}})
	}
	valid := "2026-10-17T19:41:37.1657703Z ##[error]PR #3036 carries GitHub app attribution: chatgpt-codex-connector (performed_via_github_app)\n2026-10-17T19:41:37.1687348Z ##[error]Process completed with exit code 1.\n"
	data["actions/jobs/77/logs"] = []byte(valid)
	c := checker(t, data)
	c.Repository = "RakuenSoftware/aimee"
	if !c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("approved legacy evidence denied")
	}
	// The shell gate also lived in the dedicated workflow before the Go gate.
	run["path"] = ".github/workflows/pr-attribution.yml"
	data["actions/runs/88"] = encoded(run)
	if !c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("dedicated legacy workflow denied")
	}
	// An old body denial is resolved only by a currently clean body for
	// the same approved badge subject; it cannot hide another content error.
	bodyLine := "2026-10-17T19:41:37.1670000Z ##[error]PR #3036 body carries AI attribution\n"
	combined := strings.Replace(valid, "2026-10-17T19:41:37.1687348Z", bodyLine+"2026-10-17T19:41:37.1687348Z", 1)
	data["actions/jobs/77/logs"] = []byte(combined)
	if !c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("remediated live body denied")
	}
	badIssue := issue(3036, map[string]any{"id": approved.appID, "slug": approved.app})
	badIssue["body"] = "Generated by Claude"
	savedIssue := data["issues/3036"]
	data["issues/3036"] = encoded(badIssue)
	if c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("live body attribution waived")
	}
	data["issues/3036"] = savedIssue
	data["actions/jobs/77/logs"] = []byte(strings.Replace(combined, "PR #3036 body", "PR #3051 body", 1))
	if c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("another body's denial waived")
	}
	data["actions/jobs/77/logs"] = []byte(valid)
	// The real #3036 failure assessed an earlier head, before its approved
	// final head. Both directions require verified immutable ancestry.
	forward := "compare/" + approved.head + "..." + head
	data[forward] = []byte(`{"status":"diverged"}`)
	reverse := "compare/" + head + "..." + approved.head
	data[reverse] = encoded(map[string]any{"status": "ahead", "base_commit": map[string]string{"sha": head}, "merge_base_commit": map[string]string{"sha": head}})
	if !c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("earlier approved PR revision denied")
	}
	delete(data, reverse)
	if c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("unrelated revision admitted")
	}
	data[forward] = encoded(map[string]any{"status": "ahead", "base_commit": map[string]string{"sha": approved.head}, "merge_base_commit": map[string]string{"sha": approved.head}})
	for _, bad := range []string{valid + valid, strings.Replace(valid, "3036", "3096", 1), valid + "2026-10-17T19:41:37.1657703Z ##[error]unknown failure\n", strings.Replace(valid, "chatgpt-codex-connector", "claude", 1)} {
		data["actions/jobs/77/logs"] = []byte(bad)
		if c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
			t.Fatal("ambiguous or unapproved old error waived")
		}
	}
	data["actions/jobs/77/logs"] = []byte(valid)
	delete(job, "steps")
	data["actions/jobs/77"] = encoded(job)
	if c.historicalFailureOutsideRange(context.Background(), head, base, 77) {
		t.Fatal("legacy identity/trailer checks not proven")
	}
}

// Rejected PRs are examined while the walk reads on; a later page that cannot
// be read does not hide a denial an earlier page already produced.
func TestALaterUnreadablePageDoesNotHideAnEarlierDenial(t *testing.T) {
	t.Parallel()
	data := fixture()
	issues := []any{issue(3051, map[string]any{"id": 1236702, "slug": "claude"})}
	for i := 1; i < 100; i++ {
		issues = append(issues, issue(i, nil))
	}
	data[catalogPath] = encoded(issues)
	data["link:"+catalogPath] = []byte(`<https://api.github.com/repositories/1/issues?after=c2>; rel="next"`)
	data["pulls/3051"] = []byte(`{"number":3051,"commits":1,"merge_commit_sha":null,"base":{"sha":"cccccccccccccccccccccccccccccccccccccccc"},"head":{"sha":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}`)
	data["compare/"+strings.Repeat("c", 40)+"..."+strings.Repeat("a", 40)+"?per_page=100&page=1"] = encoded(map[string]any{"total_commits": 1, "commits": []any{humanCommit(head)}})
	// Page two (after=c2) is absent: its read fails, as a production read
	// does, with an execution error.
	c := checker(t, data)
	list := c.List
	c.List = func(ctx context.Context, path string) ([]byte, string, error) {
		b, link, err := list(ctx, path)
		if err != nil {
			return nil, "", &ExecutionError{Code: "api_read", Message: err.Error()}
		}
		return b, link, nil
	}
	err := c.CheckRange(context.Background(), base, head)
	if err == nil || !strings.Contains(err.Error(), "rejected PR #3051") {
		t.Fatalf("an unreadable later page hid the denial: %v", err)
	}
}
