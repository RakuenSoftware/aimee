package delegates

import "testing"

func TestClassifyLivenessEmpty(t *testing.T) {
	for _, input := range []string{"", "   ", "\t\n\r", "  \n  "} {
		v := ClassifyLiveness(input)
		if !v.Empty || !v.Degenerate {
			t.Fatalf("input %q: got %+v, want Empty=true Degenerate=true", input, v)
		}
	}
	for _, input := range []string{"hello", "  hello  ", "done."} {
		v := ClassifyLiveness(input)
		if v.Empty || v.Degenerate {
			t.Fatalf("input %q: got %+v, want Empty=false Degenerate=false", input, v)
		}
	}
}

func TestClassifyLivenessDegenerate(t *testing.T) {
	cases := []struct {
		name  string
		input string
		want  bool
	}{
		{"single_punct", "%", true},
		{"single_quote", `"`, true},
		{"repeated_quotes", "\"\n\"\n\"\n\"\n\"\n\"\n\"\n\"\n", true},
		{"repetitive_numbers", "1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1. 1.", true},
		{"numeric_only_dots", "0123456789.0123456789.0123456789.0123456789", true},
		{"bare_dollar_call", `$env_get{name="AIMEE_DELEGATE_TASK"}`, true},
		{"bare_dollar_padded", "  $bash{cmd=\"date\"}\n", true},
		{"raw_xml_markup", "<tool_call>\n<function=search_code>\n<parameter=query>foo</parameter>\n</function>\n</tool_call>\n", true},
		{"raw_xml_short", "<tool_call>\n</function>\n", true},
		{"prose_mentioning_xml", "This answer discusses the raw markup.\n</tool_call>\n</function>\n", false},
		{"literal_xml_mention", "I saw a literal </tool_call> marker in logs.", false},
		{"raw_invoke", "<invoke name=\"bash\">\n<parameter name=\"command\">ls</parameter>\n</invoke>\n", true},
		{"literal_invoke_mention", "I saw a literal <invoke name=\"bash\"> marker.", false},
		{"raw_bracket_pair", "[TOOL_CALL]\n{tool => \"search_code\", args => {--query \"foo\"}}\n[/TOOL_CALL]\n", true},
		{"prose_with_leaked_bracket_pair", "I will check the code.\n[TOOL_CALL]\n{tool => \"search_code\", args => {--query \"foo\"}}\n[/TOOL_CALL]\n", true},
		{"literal_bracket_mention", "I saw a literal [TOOL_CALL] marker in logs.", false},
		{"leaked_json_tool_call", "I will check now.\n<tool_call>{\"name\":\"read_file\",\"arguments\":{\"path\":\"a.c\"}}</tool_call>\n", true},
		{"bare_json_tool_call", `<tool_call>{"name":"x"}</tool_call>`, true},
		{"unclosed_xml_function_call", "<tool_call>\n<function=command>\n<parameter=command>rg foo</parameter>", true},
		{"empty_tool_call_prose", "The parser strips empty <tool_call></tool_call> markers when rendering.", false},
		{"raw_diff_only", "-   if (!liveness_is_empty_response(partial_text))\n+   if (!liveness_is_degenerate_response(partial_text))\n", true},
		{"prose_with_diff", "Patch applied cleanly.\n+   if (!liveness_is_empty_response(partial_text))\n+   if (!liveness_is_degenerate_response(partial_text))\n", false},
		{"signal_sentence", "3. The file does not exist.", false},
		{"signal_token", "LOCAL254_OK", false},
		{"signal_dollar_in_prose", `The literal $env_get{name="x"} was printed.`, false},
		{"signal_number", "42", false},
	}
	for _, tc := range cases {
		v := ClassifyLiveness(tc.input)
		if v.Degenerate != tc.want {
			t.Errorf("%s: Degenerate=%v, want %v", tc.name, v.Degenerate, tc.want)
		}
	}
}

func TestClassifyLivenessUnexecutedPlanAndPrematureStop(t *testing.T) {
	unexec := "I'll inspect the repository to find the callers.\n```bash\nrg -n \"liveness\" src/\n```\n"
	if v := ClassifyLiveness(unexec); !v.UnexecutedPlan || !v.PrematureStop {
		t.Fatalf("unexecuted plan: got %+v, want UnexecutedPlan=true PrematureStop=true", v)
	}

	findings := "Found two callers of the helper in the server.\n" +
		"The first is in src/server/compute/server_compute.c.\n" +
		"The second is in src/server/agent/posix_agent_runtime.c.\n" +
		"```bash\nrg -n \"liveness\" src/\n```\n"
	if v := ClassifyLiveness(findings); v.UnexecutedPlan || v.PrematureStop {
		t.Fatalf("findings with example command: got %+v, want false", v)
	}

	premature := []string{
		"I inspected src/foo.c and found the bug.\nNext, I'll update src/foo.c and run the test suite.",
		"I edited the config file. Next, you can run make test to verify.",
		"I'll check the build output.\n```\nmake test\n```\n",
		"I cleaned up 3 files. Let me know if you'd like me to continue.",
		"I refactored part of auth.c. Would you like me to continue with the rest?",
		"Opened PR #42. Waiting for CI to finish before merging.",
		"Checks are still pending; I'll report back once they pass.",
	}
	for _, input := range premature {
		if v := ClassifyLiveness(input); !v.PrematureStop {
			t.Errorf("expected PrematureStop=true for %q", input)
		}
	}

	allowed := []string{
		"I updated src/foo.c and verified all 14 tests pass.",
		"I am blocked by permission denied when running docker build. You will need to finish granting access first.",
	}
	for _, input := range allowed {
		if v := ClassifyLiveness(input); v.PrematureStop {
			t.Errorf("expected PrematureStop=false for %q", input)
		}
	}
}
