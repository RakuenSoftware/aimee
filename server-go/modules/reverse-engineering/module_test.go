package reverseengineering

import (
	"archive/zip"
	"bytes"
	"compress/gzip"
	"context"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func invokeCmd(t *testing.T, m *Module, verb string, args map[string]any) map[string]any {
	t.Helper()
	rawArgs, err := json.Marshal(args)
	if err != nil {
		t.Fatalf("marshal args: %v", err)
	}
	req, err := ring.EncodeCommand(verb, rawArgs)
	if err != nil {
		t.Fatalf("encode command %s: %v", verb, err)
	}
	reply, status := m.Handle(ring.ModuleInvocation{StageID: StageCommand}, req)
	if status != ring.ModuleStatusOK {
		t.Fatalf("verb %s returned bus status %d", verb, status)
	}
	body, err := ring.DecodeCommandResult(reply)
	if err != nil {
		t.Fatalf("decode result for %s: %v", verb, err)
	}
	var parsed map[string]any
	if err := json.Unmarshal(body, &parsed); err != nil {
		t.Fatalf("unmarshal result JSON for %s: %v (%s)", verb, err, string(body))
	}
	return parsed
}

func TestCommandDeclarationWireContract(t *testing.T) {
	m := NewModule()
	req := []byte{'D', 'C', 'M', 'D', 2, 0, 0, 0}
	resp, status := m.Handle(ring.ModuleInvocation{StageID: ring.StageDescribeCommands}, req)
	if status != ring.ModuleStatusOK || len(resp) < 16 {
		t.Fatalf("unexpected declaration status=%d len=%d", status, len(resp))
	}
	if magic := binary.LittleEndian.Uint32(resp[0:4]); magic != 0x524d4344 {
		t.Fatalf("bad magic %#x", magic)
	}
	if ver := binary.LittleEndian.Uint32(resp[4:8]); ver != 2 {
		t.Fatalf("bad version %d", ver)
	}
	if stage := binary.LittleEndian.Uint32(resp[12:16]); stage != StageCommand {
		t.Fatalf("bad invoke stage %d", stage)
	}
	count := int(binary.LittleEndian.Uint32(resp[8:12]))
	if count != len(DeclaredCommands()) {
		t.Fatalf("declared count %d != %d", count, len(DeclaredCommands()))
	}
	// Reject wrong version fail-closed.
	if _, st := m.Handle(ring.ModuleInvocation{StageID: ring.StageDescribeCommands}, []byte{'D', 'C', 'M', 'D', 1, 0, 0, 0}); st != ring.ModuleStatusInvalidRequest {
		t.Fatalf("expected invalid request for v1 declaration, got %d", st)
	}
}

func TestInspectAndELFGoBinaryOnSelfExecutable(t *testing.T) {
	exe, err := os.Executable()
	if err != nil {
		t.Fatalf("os.Executable: %v", err)
	}
	m := NewModule()

	tri := invokeCmd(t, m, "inspect", map[string]any{"path": exe})
	if tri["status"] != "ok" {
		t.Fatalf("inspect failed: %v", tri)
	}
	ev := tri["evidence"].(map[string]any)
	if ev["provenance_tier"] != "tier3_untrusted" {
		t.Fatalf("expected tier3_untrusted provenance, got %v", ev["provenance_tier"])
	}
	summary := ev["summary"].(map[string]any)
	if summary["primary_format"] != "elf" {
		t.Fatalf("expected elf on Linux test binary, got %v", summary["primary_format"])
	}

	bin := invokeCmd(t, m, "binary", map[string]any{"path": exe, "limit": 25})
	if bin["status"] != "ok" {
		t.Fatalf("binary failed: %v", bin)
	}
	hard := invokeCmd(t, m, "hardening", map[string]any{"path": exe})
	if hard["status"] != "ok" {
		t.Fatalf("hardening failed: %v", hard)
	}
	hardObs := hard["evidence"].(map[string]any)["observed"].(map[string]any)
	for _, k := range []string{"pie", "nx", "relro", "canary", "stripped"} {
		if _, ok := hardObs[k]; !ok {
			t.Fatalf("missing hardening field %s", k)
		}
	}

	gobi := invokeCmd(t, m, "go_binary", map[string]any{"path": exe})
	if gobi["status"] != "ok" {
		t.Fatalf("go_binary failed: %v", gobi)
	}
	goSummary := gobi["evidence"].(map[string]any)["summary"].(map[string]any)
	if !strings.HasPrefix(goSummary["go_version"].(string), "go") {
		t.Fatalf("unexpected go_version: %v", goSummary["go_version"])
	}

	imps := invokeCmd(t, m, "imports", map[string]any{"path": exe, "limit": 10})
	if imps["status"] != "ok" {
		t.Fatalf("imports failed: %v", imps)
	}
	exps := invokeCmd(t, m, "exports", map[string]any{"path": exe, "limit": 10})
	if exps["status"] != "ok" {
		t.Fatalf("exports failed: %v", exps)
	}
}

func TestAdmissionLimitReportsExactRequiredValue(t *testing.T) {
	dir := t.TempDir()
	p := filepath.Join(dir, "sample.bin")
	payload := bytes.Repeat([]byte("A"), 2048)
	if err := os.WriteFile(p, payload, 0600); err != nil {
		t.Fatal(err)
	}
	m := NewModule()
	res := invokeCmd(t, m, "inspect", map[string]any{"path": p, "max_file_bytes": 512})
	if res["status"] != "error" {
		t.Fatalf("expected budget error, got %v", res)
	}
	ed := res["error"].(map[string]any)
	if ed["category"] != string(CategoryAdjustableBudget) || ed["retry_class"] != string(ChangeFirst) {
		t.Fatalf("unexpected error classification: %v", ed)
	}
	lim := ed["limit"].(map[string]any)
	if int64(lim["required_value"].(float64)) != 2048 {
		t.Fatalf("expected required_value=2048, got %v", lim["required_value"])
	}
}

func TestDeliveryBudgetRetainsAndPagesEvidence(t *testing.T) {
	dir := t.TempDir()
	p := filepath.Join(dir, "many_strings.bin")
	var buf bytes.Buffer
	for i := 0; i < 400; i++ {
		buf.WriteString("signal_token_value_")
		buf.WriteString(strings.Repeat("x", 32))
		buf.WriteByte(0)
	}
	if err := os.WriteFile(p, buf.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	m := NewModule()
	// Lower delivery_budget_bytes to 1024 to trigger summary + retained delivery.
	upd := invokeCmd(t, m, "settings", map[string]any{
		"action":            "update",
		"expected_revision": 1,
		"changes": []map[string]any{
			{"setting": "delivery_budget_bytes", "action": "set", "value": 1024},
		},
	})
	if upd["status"] != "ok" || uint64(upd["revision"].(float64)) != 2 {
		t.Fatalf("settings update failed: %v", upd)
	}

	res := invokeCmd(t, m, "strings", map[string]any{"path": p, "limit": 400})
	if res["status"] != "ok" {
		t.Fatalf("delivery budget must never refuse, got %v", res)
	}
	delivery, ok := res["delivery"].(map[string]any)
	if !ok || delivery["retained"] != true {
		t.Fatalf("expected retained delivery notice, got %v", res)
	}
	evID := delivery["evidence_id"].(string)

	page := invokeCmd(t, m, "evidence", map[string]any{
		"action":      "page",
		"evidence_id": evID,
		"field":       "strings",
		"offset":      10,
		"limit":       5,
	})
	if page["status"] != "ok" {
		t.Fatalf("paging retained evidence failed: %v", page)
	}
	items := page["items"].([]any)
	if len(items) != 5 {
		t.Fatalf("expected 5 paged items, got %d", len(items))
	}
}

func TestArchiveZipASARAndZipBombGuard(t *testing.T) {
	dir := t.TempDir()
	// 1. Normal ZIP with a member preview.
	zipPath := filepath.Join(dir, "sample.zip")
	var zb bytes.Buffer
	zw := zip.NewWriter(&zb)
	fw, err := zw.Create("hello.txt")
	if err != nil {
		t.Fatal(err)
	}
	_, _ = fw.Write([]byte("hello from archive"))
	_ = zw.Close()
	if err := os.WriteFile(zipPath, zb.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}

	m := NewModule()
	ar := invokeCmd(t, m, "archive", map[string]any{"path": zipPath, "member": "hello.txt"})
	if ar["status"] != "ok" {
		t.Fatalf("zip inspect failed: %v", ar)
	}
	entries := ar["evidence"].(map[string]any)["observed"].(map[string]any)["entries"].([]any)
	if len(entries) != 1 || entries[0].(map[string]any)["preview_utf8"] != "hello from archive" {
		t.Fatalf("unexpected member preview: %v", entries)
	}

	// 2. High-ratio ZIP must be refused by max_inflate_ratio.
	bombPath := filepath.Join(dir, "ratio.zip")
	var bb bytes.Buffer
	bw := zip.NewWriter(&bb)
	bfw, _ := bw.Create("zeros.bin")
	_, _ = bfw.Write(bytes.Repeat([]byte{0}, 256*1024))
	_ = bw.Close()
	if err := os.WriteFile(bombPath, bb.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	bombRes := invokeCmd(t, m, "archive", map[string]any{"path": bombPath, "max_inflate_ratio": 10})
	if bombRes["status"] != "error" {
		t.Fatalf("expected zip-bomb ratio refusal, got %v", bombRes)
	}
	if bombRes["error"].(map[string]any)["category"] != string(CategoryAdjustableBudget) {
		t.Fatalf("expected adjustable_budget refusal, got %v", bombRes["error"])
	}

	// 3. Synthetic ASAR archive.
	headerJSON := []byte(`{"files":{"app.js":{"size":11,"offset":"0"}}}`)
	var asar bytes.Buffer
	_ = binary.Write(&asar, binary.LittleEndian, uint32(4))
	_ = binary.Write(&asar, binary.LittleEndian, uint32(8+len(headerJSON)))
	_ = binary.Write(&asar, binary.LittleEndian, uint32(4+len(headerJSON)))
	_ = binary.Write(&asar, binary.LittleEndian, uint32(len(headerJSON)))
	asar.Write(headerJSON)
	asar.WriteString("console.log")
	asarPath := filepath.Join(dir, "app.asar")
	if err := os.WriteFile(asarPath, asar.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	asarRes := invokeCmd(t, m, "archive", map[string]any{"path": asarPath, "member": "app.js"})
	if asarRes["status"] != "ok" {
		t.Fatalf("asar inspect failed: %v", asarRes)
	}
	asarEntries := asarRes["evidence"].(map[string]any)["observed"].(map[string]any)["entries"].([]any)
	if asarEntries[0].(map[string]any)["preview_utf8"] != "console.log" {
		t.Fatalf("unexpected asar member preview: %v", asarEntries)
	}
}

func TestModelArtifactsGGUFSafetensorsAndStaticPickle(t *testing.T) {
	dir := t.TempDir()
	m := NewModule()

	// 1. Minimal GGUF v3 header with 1 string KV ("general.architecture"="llama").
	var gguf bytes.Buffer
	gguf.WriteString("GGUF")
	_ = binary.Write(&gguf, binary.LittleEndian, uint32(3))
	_ = binary.Write(&gguf, binary.LittleEndian, uint64(0))
	_ = binary.Write(&gguf, binary.LittleEndian, uint64(1))
	key := "general.architecture"
	val := "llama"
	_ = binary.Write(&gguf, binary.LittleEndian, uint64(len(key)))
	gguf.WriteString(key)
	_ = binary.Write(&gguf, binary.LittleEndian, uint32(8)) // STRING
	_ = binary.Write(&gguf, binary.LittleEndian, uint64(len(val)))
	gguf.WriteString(val)
	ggufPath := filepath.Join(dir, "tiny.gguf")
	_ = os.WriteFile(ggufPath, gguf.Bytes(), 0600)

	gRes := invokeCmd(t, m, "model_artifact", map[string]any{"path": ggufPath})
	if gRes["status"] != "ok" {
		t.Fatalf("gguf failed: %v", gRes)
	}
	if gRes["evidence"].(map[string]any)["summary"].(map[string]any)["architecture"] != "llama" {
		t.Fatalf("unexpected gguf summary: %v", gRes)
	}

	// 2. Safetensors header.
	stHeader := []byte(`{"weight":{"dtype":"F16","shape":[2,2],"data_offsets":[0,8]}}`)
	var st bytes.Buffer
	_ = binary.Write(&st, binary.LittleEndian, uint64(len(stHeader)))
	st.Write(stHeader)
	st.Write(make([]byte, 8))
	stPath := filepath.Join(dir, "tiny.safetensors")
	_ = os.WriteFile(stPath, st.Bytes(), 0600)

	stRes := invokeCmd(t, m, "model_artifact", map[string]any{"path": stPath})
	if stRes["status"] != "ok" || int(stRes["evidence"].(map[string]any)["summary"].(map[string]any)["tensor_count"].(float64)) != 1 {
		t.Fatalf("safetensors failed: %v", stRes)
	}

	// 3. Static pickle opcode walk (never executes; flags GLOBAL + REDUCE).
	pkl := []byte{0x80, 0x04, 'c'}
	pkl = append(pkl, []byte("os\nsystem\nR.")...)
	pklPath := filepath.Join(dir, "sample.pkl")
	_ = os.WriteFile(pklPath, pkl, 0600)

	pRes := invokeCmd(t, m, "model_artifact", map[string]any{"path": pklPath})
	if pRes["status"] != "ok" {
		t.Fatalf("pickle scan failed: %v", pRes)
	}
	pObs := pRes["evidence"].(map[string]any)["observed"].(map[string]any)
	if pObs["executed_unpickle"] != false {
		t.Fatalf("executed_unpickle must be false")
	}
	globals := pObs["globals"].([]any)
	if len(globals) != 1 || globals[0] != "os.system" {
		t.Fatalf("expected os.system global, got %v", globals)
	}
}

func TestCompareEvidenceUnknownsAndSettingsCAS(t *testing.T) {
	dir := t.TempDir()
	aPath := filepath.Join(dir, "a.bin")
	bPath := filepath.Join(dir, "b.bin")
	_ = os.WriteFile(aPath, []byte("alpha_one\x00shared_token\x00"), 0600)
	_ = os.WriteFile(bPath, []byte("beta_two\x00shared_token\x00"), 0600)

	m := NewModule()
	ea := invokeCmd(t, m, "strings", map[string]any{"path": aPath})["evidence"].(map[string]any)["evidence_id"].(string)
	eb := invokeCmd(t, m, "strings", map[string]any{"path": bPath})["evidence"].(map[string]any)["evidence_id"].(string)

	cmp := invokeCmd(t, m, "compare", map[string]any{
		"before_evidence_id": ea,
		"after_evidence_id":  eb,
		"field":              "strings",
	})
	if cmp["status"] != "ok" {
		t.Fatalf("compare failed: %v", cmp)
	}
	c := cmp["comparison"].(map[string]any)
	if int(c["common_count"].(float64)) != 1 {
		t.Fatalf("expected 1 common string, got %v", c)
	}

	// Unknowns lifecycle.
	uAdd := invokeCmd(t, m, "unknowns", map[string]any{"action": "add", "question": "Does beta_two gate feature X?", "evidence_ids": []string{eb}})
	uid := uAdd["unknown"].(map[string]any)["unknown_id"].(string)
	uRes := invokeCmd(t, m, "unknowns", map[string]any{"action": "resolve", "unknown_id": uid, "resolution": "Confirmed via config parser."})
	if uRes["unknown"].(map[string]any)["status"] != "resolved" {
		t.Fatalf("expected resolved unknown: %v", uRes)
	}

	// Settings CAS conflict check.
	conflict := invokeCmd(t, m, "settings", map[string]any{
		"action":            "update",
		"expected_revision": 999,
		"changes":           []map[string]any{{"setting": "max_strings", "action": "set", "value": 100}},
	})
	if conflict["status"] != "error" || conflict["error"].(map[string]any)["category"] != string(CategoryConflict) {
		t.Fatalf("expected revision conflict, got %v", conflict)
	}
}

type fakeBackend struct {
	run func(ctx context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail)
}

func (f fakeBackend) Name() string { return "fake-static" }
func (f fakeBackend) Run(ctx context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail) {
	return f.run(ctx, req)
}

func TestDisassemblePolicyAndBackendOutcome(t *testing.T) {
	dir := t.TempDir()
	binPath := filepath.Join(dir, "tiny.bin")
	_ = os.WriteFile(binPath, []byte{0x7f, 'E', 'L', 'F', 0, 0, 0, 0}, 0600)

	// 1. Unconfigured backend returns PrerequisiteUnavailable with ask_user_first=true.
	mNone := NewModule(WithBackend(nil))
	rNone := invokeCmd(t, mNone, "disassemble", map[string]any{"path": binPath})
	if rNone["status"] != "error" || rNone["error"].(map[string]any)["category"] != string(CategoryPrerequisiteUnavailable) || rNone["error"].(map[string]any)["ask_user_first"] != true {
		t.Fatalf("expected prerequisite_unavailable with ask_user_first, got %v", rNone)
	}

	// 2. Non-static mode denied by policy.
	rDyn := invokeCmd(t, mNone, "disassemble", map[string]any{"path": binPath, "mode": "inject"})
	if rDyn["status"] != "error" || rDyn["error"].(map[string]any)["category"] != string(CategoryPolicyDenied) {
		t.Fatalf("expected policy_denied for non-static mode, got %v", rDyn)
	}

	// 3. Working read-only backend produces Tier-3 Evidence.
	mOK := NewModule(WithBackend(fakeBackend{
		run: func(_ context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail) {
			return DisassembleResult{Engine: "fake-static", Output: "0x0: xor eax, eax\n0x2: ret\n"}, nil
		},
	}))
	rOK := invokeCmd(t, mOK, "disassemble", map[string]any{"path": binPath, "symbol": "main"})
	if rOK["status"] != "ok" {
		t.Fatalf("expected ok disassemble result, got %v", rOK)
	}
}

func TestInlineContentBase64InspectStringsAndDisassemble(t *testing.T) {
	payload := append([]byte{0x7f, 'E', 'L', 'F', 2, 1, 1, 0}, []byte("vertex_record_table\x00light_header_v1\x00")...)
	b64 := base64.StdEncoding.EncodeToString(payload)

	var stagedPath string
	var stagedBytes []byte
	m := NewModule(WithBackend(fakeBackend{
		run: func(_ context.Context, req DisassembleRequest) (DisassembleResult, *ErrorDetail) {
			stagedPath = req.Path
			b, err := os.ReadFile(req.Path)
			if err != nil {
				return DisassembleResult{}, targetUnavailableError("re.disassemble", err.Error(), "")
			}
			stagedBytes = b
			return DisassembleResult{Engine: "fake-static", Output: "0x0: nop\n"}, nil
		},
	}))

	// 1. re.inspect with inline base64 works without the path existing on the server.
	ins := invokeCmd(t, m, "inspect", map[string]any{
		"path":           "/client-only/game/disc.bin",
		"content_base64": b64,
	})
	if ins["status"] != "ok" {
		t.Fatalf("expected ok inline inspect, got %v", ins)
	}
	ev, ok := ins["evidence"].(map[string]any)
	if !ok {
		t.Fatalf("missing evidence envelope: %v", ins)
	}
	target, ok := ev["target"].(map[string]any)
	if !ok || target["path"] != "/client-only/game/disc.bin" || target["format"] != "elf" {
		t.Fatalf("unexpected inline target: %v", ev)
	}

	// 2. re.strings extracts strings from inline bytes.
	strResp := invokeCmd(t, m, "strings", map[string]any{
		"path":           "/client-only/game/disc.bin",
		"content_base64": b64,
		"pattern":        "vertex_record",
	})
	if strResp["status"] != "ok" {
		t.Fatalf("expected ok inline strings, got %v", strResp)
	}

	// 3. re.disassemble stages inline bytes to a temporary file and removes it afterwards.
	dis := invokeCmd(t, m, "disassemble", map[string]any{
		"path":           "/client-only/game/disc.bin",
		"content_base64": b64,
	})
	if dis["status"] != "ok" {
		t.Fatalf("expected ok inline disassemble, got %v", dis)
	}
	if !bytes.Equal(stagedBytes, payload) {
		t.Fatalf("staged bytes mismatch: got %d bytes", len(stagedBytes))
	}
	if stagedPath == "" || stagedPath == "/client-only/game/disc.bin" {
		t.Fatalf("expected staged temp path, got %q", stagedPath)
	}
	if _, err := os.Stat(stagedPath); !os.IsNotExist(err) {
		t.Fatalf("expected staged temp file %q to be cleaned up", stagedPath)
	}

	// 4. Invalid base64 is rejected cleanly.
	bad := invokeCmd(t, m, "inspect", map[string]any{
		"path":           "/client-only/bad.bin",
		"content_base64": "!!!not-base64!!!",
	})
	if bad["status"] != "error" || bad["error"].(map[string]any)["category"] != string(CategoryInvalidRequest) {
		t.Fatalf("expected invalid_request for bad base64, got %v", bad)
	}

	// 5. Gzip-compressed inline payload (content_encoding="gzip") decompresses and inspects cleanly.
	var gzBuf bytes.Buffer
	gzw := gzip.NewWriter(&gzBuf)
	if _, err := gzw.Write(payload); err != nil {
		t.Fatalf("gzip write: %v", err)
	}
	if err := gzw.Close(); err != nil {
		t.Fatalf("gzip close: %v", err)
	}
	gzB64 := base64.StdEncoding.EncodeToString(gzBuf.Bytes())
	gzIns := invokeCmd(t, m, "inspect", map[string]any{
		"path":             "/client-only/game/retail.exe",
		"content_base64":   gzB64,
		"content_encoding": "gzip",
	})
	if gzIns["status"] != "ok" {
		t.Fatalf("expected ok gzip inline inspect, got %v", gzIns)
	}
	gzTarget := gzIns["evidence"].(map[string]any)["target"].(map[string]any)
	if gzTarget["format"] != "elf" || int(gzTarget["size_bytes"].(float64)) != len(payload) {
		t.Fatalf("unexpected gzip inline target: %v", gzTarget)
	}

	// 6. Gzip inline payload enforces max_file_bytes on decompressed size (zip-bomb guard).
	over := invokeCmd(t, m, "inspect", map[string]any{
		"path":             "/client-only/game/retail.exe",
		"content_base64":   gzB64,
		"content_encoding": "gzip",
		"max_file_bytes":   64,
	})
	if over["status"] != "error" || over["error"].(map[string]any)["category"] != string(CategoryAdjustableBudget) {
		t.Fatalf("expected adjustable_budget error for oversized gzip payload, got %v", over)
	}

	// 7. Unsupported content_encoding and corrupt gzip payloads are rejected.
	badEnc := invokeCmd(t, m, "inspect", map[string]any{
		"path":             "/client-only/game/retail.exe",
		"content_base64":   b64,
		"content_encoding": "br",
	})
	if badEnc["status"] != "error" || badEnc["error"].(map[string]any)["category"] != string(CategoryInvalidRequest) {
		t.Fatalf("expected invalid_request for unsupported content_encoding, got %v", badEnc)
	}
	badGz := invokeCmd(t, m, "inspect", map[string]any{
		"path":             "/client-only/game/retail.exe",
		"content_base64":   b64,
		"content_encoding": "gzip",
	})
	if badGz["status"] != "error" || badGz["error"].(map[string]any)["category"] != string(CategoryInvalidRequest) {
		t.Fatalf("expected invalid_request for corrupt gzip payload, got %v", badGz)
	}
}

func TestHandleAcceptsV2ContextCommandFrame(t *testing.T) {
	m := NewModule()
	frame, err := ring.EncodeCommandWithContext("settings", json.RawMessage(`{}`), ring.CommandContext{
		Authenticated:     true,
		Principal:         "operator",
		TransportIdentity: "unix",
		UserAuthority:     true,
	})
	if err != nil {
		t.Fatalf("encode v2 context command: %v", err)
	}
	reply, status := m.Handle(ring.ModuleInvocation{StageID: StageCommand}, frame)
	if status != ring.ModuleStatusOK {
		t.Fatalf("expected ModuleStatusOK for v2 context frame, got %v", status)
	}
	body, err := ring.DecodeCommandResult(reply)
	if err != nil {
		t.Fatalf("decode result: %v", err)
	}
	var parsed map[string]any
	if err := json.Unmarshal(body, &parsed); err != nil {
		t.Fatalf("unmarshal result: %v (%s)", err, string(body))
	}
	if parsed["status"] != "ok" {
		t.Fatalf("expected status=ok from settings, got %v", parsed)
	}
}
