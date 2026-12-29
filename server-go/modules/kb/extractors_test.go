package kb

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestExtractCodeGoAndC(t *testing.T) {
	goSrc := `package demo
import (
	"fmt"
	"github.com/org/pkg"
)
func RunTask(x int) int {
	fmt.Println(x)
	return helper(x)
}
func helper(v int) int { return v + 1 }
`
	res := ExtractCode(".go", goSrc, 64)
	if !res.Supported || len(res.Imports) != 2 || len(res.Definitions) != 2 || len(res.Exports) != 1 {
		t.Fatalf("go extract = %+v", res)
	}
	if res.Exports[0] != "RunTask" {
		t.Fatalf("exports = %v, want [RunTask]", res.Exports)
	}

	cSrc := `#include <stdio.h>
#include "local.h"
#define MAX_ITEMS 10
int compute(int a) {
    return helper(a);
}
`
	cRes := ExtractCode(".c", cSrc, 64)
	if !cRes.Supported || len(cRes.Imports) != 2 || !cRes.Imports[0].IsSys || cRes.Imports[1].IsSys {
		t.Fatalf("c imports = %+v", cRes.Imports)
	}
	if len(cRes.Definitions) != 2 || cRes.Definitions[0].Kind != "macro" || cRes.Definitions[1].Name != "compute" {
		t.Fatalf("c defs = %+v", cRes.Definitions)
	}
}

func TestCodeExtractStageAndOutlineMatch(t *testing.T) {
	src := "func Alpha() {\n\tdoWork()\n}\n"
	reqBytes, _ := json.Marshal(CodeExtractRequest{
		Version:    1,
		Op:         "outline",
		Ext:        ".go",
		Content:    src,
		SnapshotID: "snap1",
	})
	reply, status := handleCodeExtract(ring.ModuleInvocation{StageID: StageCodeExtract}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d", status)
	}
	var resp CodeExtractResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(resp.Outline, "Alpha") || !strings.Contains(resp.Outline, "snap1") {
		t.Fatalf("outline = %q", resp.Outline)
	}
	if line := MatchLine(src, "doWork()"); line != 2 {
		t.Fatalf("MatchLine = %d, want 2", line)
	}
	if id := ImportIdentity("src/a/foo.ts", "../b/bar"); id != "src/b/bar" {
		t.Fatalf("ImportIdentity = %q, want src/b/bar", id)
	}
}
