package attribution

import (
	"context"
	"encoding/json"
	"fmt"
	"net/url"
	"regexp"
	"strings"
)

// catalogPath lists every issue and PR, oldest first. GitHub refuses page
// numbers past the first thousand entries of a large repository ("use cursor
// based pagination"), so the walk follows the Link header's cursor instead.
const catalogPath = "issues?state=all&filter=all&sort=created&direction=asc&per_page=100"

// nextCursor is the `after` cursor of the Link header's rel="next" target, or
// "" when the header names no next page. Only the cursor is taken: the walk
// stays on the repository path it was given, whatever the link points at.
func nextCursor(link string) string {
	for _, part := range strings.Split(link, ",") {
		target, params, found := strings.Cut(strings.TrimSpace(part), ";")
		if !found || !strings.Contains(strings.ReplaceAll(params, " ", ""), `rel="next"`) {
			continue
		}
		parsed, err := url.Parse(strings.Trim(strings.TrimSpace(target), "<>"))
		if err != nil {
			return ""
		}
		return parsed.Query().Get("after")
	}
	return ""
}

var shaPattern = regexp.MustCompile(`^[0-9a-f]{40}([0-9a-f]{24})?$`)

// A trailer or footer may follow any run of non-letter, non-digit characters --
// the standard footer is "🤖 Generated with [Claude Code](...)", and an emoji,
// bullet or markdown marker in front of it must not hide it. A session link is
// refused wherever it appears, not only at the start of a line.
var attributionText = regexp.MustCompile(`(?im)(^[^\p{L}\p{N}\n]*(co-authored-by\s*:|(claude|codex|chatgpt|copilot)-session\s*:|generated\s+(with|by)\s+\[?(claude|codex|chatgpt|copilot|github copilot)\b)|https?://\S*/(code/)?session[_/-])`)
var assistantName = regexp.MustCompile(`(?i)^(claude( code)?|codex|chatgpt|(github )?copilot|copilot-swe-agent|aimee-wfe)(\[bot\]|[- ]bot|[- ]agent)?$`)
var assistantEmail = regexp.MustCompile(`(?i)^((noreply|claude)@anthropic\.com|(codex|noreply)@openai\.com|wfe@aimee\.local|([0-9]+\+)?(claude|claude-code|codex|chatgpt|copilot|copilot-swe-agent)(\[bot\])?@users\.noreply\.github\.com)$`)

// ValidSHA accepts only full immutable Git object IDs, never ref names/options.
func ValidSHA(sha string) bool {
	return shaPattern.MatchString(sha) && strings.Trim(sha, "0") != ""
}

// CheckIssue requires the issue representation, since pull objects can omit the
// immutable performed_via_github_app badge. Missing fields never mean clean.
func CheckIssue(raw []byte, number int) error {
	var issue struct {
		Number int             `json:"number"`
		Title  *string         `json:"title"`
		Body   json.RawMessage `json:"body"`
		App    json.RawMessage `json:"performed_via_github_app"`
	}
	if json.Unmarshal(raw, &issue) != nil || issue.Number != number || number <= 0 || issue.Title == nil || len(issue.Body) == 0 || len(issue.App) == 0 {
		return fmt.Errorf("PR #%d: incomplete issue attribution metadata", number)
	}
	var body *string
	if json.Unmarshal(issue.Body, &body) != nil {
		return fmt.Errorf("PR #%d: malformed body", number)
	}
	if string(issue.App) != "null" {
		var app struct {
			ID   int64  `json:"id"`
			Slug string `json:"slug"`
		}
		if json.Unmarshal(issue.App, &app) != nil || app.ID <= 0 || app.Slug == "" {
			return fmt.Errorf("PR #%d: malformed app attribution", number)
		}
		// No app identity allowlist: renamed/new assistants and app display names
		// cannot evade an absolute restriction on opening-entry attribution.
		return fmt.Errorf("PR #%d carries GitHub app attribution: %s", number, app.Slug)
	}
	if attributionText.MatchString(*issue.Title) || body != nil && attributionText.MatchString(*body) {
		return fmt.Errorf("PR #%d carries attribution in its title/body", number)
	}
	return nil
}

type commit struct {
	SHA    string `json:"sha"`
	Commit *struct {
		Message   *string   `json:"message"`
		Author    *identity `json:"author"`
		Committer *identity `json:"committer"`
	} `json:"commit"`
}

type identity struct {
	Name  *string `json:"name"`
	Email *string `json:"email"`
}

func (c commit) check() error {
	if !ValidSHA(c.SHA) || c.Commit == nil || c.Commit.Message == nil {
		return fmt.Errorf("incomplete commit attribution metadata: %s", c.SHA)
	}
	if attributionText.MatchString(*c.Commit.Message) {
		return fmt.Errorf("commit %s carries an attribution trailer/footer", c.SHA)
	}
	for _, who := range []*identity{c.Commit.Author, c.Commit.Committer} {
		if who == nil || who.Name == nil || who.Email == nil || strings.TrimSpace(*who.Name) == "" || strings.TrimSpace(*who.Email) == "" {
			return fmt.Errorf("commit %s has incomplete raw author/committer metadata", c.SHA)
		}
		if assistantName.MatchString(strings.TrimSpace(*who.Name)) || assistantEmail.MatchString(strings.TrimSpace(*who.Email)) {
			return fmt.Errorf("commit %s carries an assistant author/committer identity", c.SHA)
		}
	}
	return nil
}

func (c *Checker) issue(ctx context.Context, number int) error {
	if c.checked[number] {
		return nil
	}
	raw, err := c.Get(ctx, fmt.Sprintf("issues/%d", number))
	if err != nil {
		return err
	}
	if err := c.checkIssue(ctx, raw, number); err != nil {
		return err
	}
	if c.checked == nil {
		c.checked = make(map[int]bool)
	}
	c.checked[number] = true
	return nil
}

// Operator-approved on 2026-11-16: these exact, closed historical PRs already
// contributed to testing at 582fa11b4e7bc55322c770d76b6aef13ad58d0aa.
// Superseded PRs retain their provenance; they are not relabelled as merged.
// Only the app badge is waived. Title/body and commit checks remain strict.
type historicalPull struct {
	head, merge string
	merged      bool
	appID       int64
	app         string
}

var approvedHistoricalPulls = map[int]historicalPull{
	3051: {head: "df8b24de887491a0c0d7882f7eb5bf1dd990eee8", merge: "df8b24de887491a0c0d7882f7eb5bf1dd990eee8", merged: true, appID: 1236702, app: "claude"},
	3046: {head: "13d0fe70a8447a60f90f90898a57587703d3dc36", merge: "262dca2d86b476260f2f959275e80986c5a05bbe", merged: false, appID: 1144995, app: "chatgpt-codex-connector"},
	3045: {head: "edbd266cce4ec28763fdcc15d08eb743c82db197", merge: "10c0c6149aa63d7d013510fa1089a3b550d295b5", merged: false, appID: 1144995, app: "chatgpt-codex-connector"},
	3044: {head: "8cdde3df1656a3cd330993e2bd956d25fcd43e77", merge: "8cdde3df1656a3cd330993e2bd956d25fcd43e77", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
	3043: {head: "2ad90a70d6c7c83c117e47df15c880ecfa1662a2", merge: "d15394b7d15ea44b1f887df5f0be608286e6d0ae", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
	3042: {head: "b87a849e0ea6951619ebc2918b97055359aa7c13", merge: "b87a849e0ea6951619ebc2918b97055359aa7c13", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
	3037: {head: "df9f5556ddb7e6dede1f58e332b4966170c95b9b", merge: "30f8129598826174be5c417c4b2587d016c95b09", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
	3036: {head: "78222d62ea1d35d942ee8f0665226debb3039942", merge: "4475fcf2f4ed010fd5a8a6d7f3e3910ad7323feb", merged: false, appID: 1144995, app: "chatgpt-codex-connector"},
	3035: {head: "460b49703eef42085f398bd393d717f378014a25", merge: "eddea638ca10e087b5d1aabd80e91f42f0cc92c7", merged: true, appID: 1236702, app: "claude"},
	3034: {head: "c13cbf69e4e1ddbf152cef6521263b54b51a7a1f", merge: "096aaf6a5d7eeeb4632d5127d8df72078bab281a", merged: true, appID: 1236702, app: "claude"},
	3033: {head: "ee40ef801115a86d85bc1f01083969b663d28ebe", merge: "490208edffaca60cf14e0c58234aef1d858b2eef", merged: true, appID: 1236702, app: "claude"},
	3032: {head: "24e5640a5f41b15461ba456808898911535c7b4c", merge: "21b29e457e34e7a8db42d9909e885acf2cbd1a66", merged: true, appID: 1236702, app: "claude"},
	3031: {head: "2fa924167bc9386c48fdc6d715563a0e6884a1d9", merge: "823a65771157c465eed1079be80297b7c32038ef", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
	3030: {head: "5229e17d3beec898e93eea81df1c069eac97c9a0", merge: "c6e933b923a67249673980cb1674f37aaf1bdb17", merged: true, appID: 1144995, app: "chatgpt-codex-connector"},
}

func (c *Checker) approvedHistoricalIssue(ctx context.Context, raw []byte, number int) bool {
	approved, ok := approvedHistoricalPulls[number]
	if c.Repository != "RakuenSoftware/aimee" || !ok {
		return false
	}
	var fields map[string]json.RawMessage
	if json.Unmarshal(raw, &fields) != nil {
		return false
	}
	var app struct {
		ID   int64  `json:"id"`
		Slug string `json:"slug"`
	}
	if json.Unmarshal(fields["performed_via_github_app"], &app) != nil || app.ID != approved.appID || app.Slug != approved.app {
		return false
	}
	fields["performed_via_github_app"] = json.RawMessage("null")
	clean, err := json.Marshal(fields)
	if err != nil || CheckIssue(clean, number) != nil {
		return false
	}
	pullRaw, err := c.Get(ctx, fmt.Sprintf("pulls/%d", number))
	if err != nil {
		return false
	}
	var pull struct {
		Number int    `json:"number"`
		Merged *bool  `json:"merged"`
		State  string `json:"state"`
		Merge  string `json:"merge_commit_sha"`
		Head   struct {
			SHA string `json:"sha"`
		} `json:"head"`
	}
	return json.Unmarshal(pullRaw, &pull) == nil && pull.Number == number && pull.Merged != nil && *pull.Merged == approved.merged && pull.State == "closed" &&
		pull.Merge == approved.merge && pull.Head.SHA == approved.head
}

func (c *Checker) checkIssue(ctx context.Context, raw []byte, number int) error {
	err := CheckIssue(raw, number)
	if _, pinned := approvedHistoricalPulls[number]; pinned && c.Repository == "RakuenSoftware/aimee" {
		if c.approvedHistoricalIssue(ctx, raw, number) {
			return nil
		}
		if err == nil {
			return fmt.Errorf("PR #%d historical identity changed", number)
		}
	}
	return err
}

// ExecutionError means the checker could not evaluate policy. It is never a
