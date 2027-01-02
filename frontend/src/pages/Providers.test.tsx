/** @vitest-environment jsdom */
import { cleanup, fireEvent, render, screen, waitFor } from "@testing-library/react";
import { afterEach, expect, it, vi } from "vitest";
import Providers from "./Providers";
import Models from "./Models";
import AddProviderModel from "../providers/AddProviderModel";

vi.mock("@rakuensoftware/smoothgui", () => ({
  Button: ({ children, variant: _v, ...props }: any) => <button {...props}>{children}</button>,
  Panel: ({ title, children }: any) => <section><h3>{title}</h3>{children}</section>,
  Modal: ({ title, children }: any) => <div role="dialog"><h3>{title}</h3>{children}</div>,
  Badge: ({ label }: any) => <span>{label}</span>,
  Spinner: () => null,
  KeyValue: ({ label, value }: any) => <div>{label}: {value}</div>,
  InlineStatus: ({ status }: any) => status ? <p>{status.msg}</p> : null,
  EmptyState: ({ message }: any) => <p>{message}</p>,
}));
afterEach(() => { cleanup(); vi.unstubAllGlobals(); });
const work = { name: "work", provider: "openai", endpoint: "https://work/v1", auth_type: "bearer", model_count: 2 };
const reply = (data: unknown, ok = true) => ({ ok, status: ok ? 200 : 400, json: async () => data });

it("adds a second provider without asking for a model", async () => {
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [work] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  await screen.findByText("work");
  expect(fetcher.mock.calls[0][0]).toBe("/api/providers");
  fireEvent.click(screen.getByText("+ Add provider"));
  expect(screen.queryByLabelText(/model/i)).toBeNull();
  fireEvent.change(screen.getByLabelText("Provider name"), { target: { value: "personal" } });
  fireEvent.change(screen.getByLabelText("Endpoint"), { target: { value: "https://personal/v1" } });
  fireEvent.click(screen.getByText("Save provider"));
  await waitFor(() => expect(screen.queryByRole("dialog")).toBeNull());
  const call = fetcher.mock.calls.find(c => c[0] === "/api/providers/save")!;
  expect(JSON.parse(call[1].body)).toEqual({ name: "personal", provider: "openai", endpoint: "https://personal/v1", auth_type: "bearer", create: true });
});

it("edits a connection while preserving an unchanged key", async () => {
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [work] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Edit provider"));
  fireEvent.change(screen.getByLabelText("Endpoint"), { target: { value: "https://new/v1" } });
  fireEvent.click(screen.getByText("Save provider"));
  await screen.findByText("Provider saved");
  const body = JSON.parse(fetcher.mock.calls.find(c => c[0] === "/api/providers/save")![1].body);
  expect(body).toEqual({ name: "work", provider: "openai", endpoint: "https://new/v1", auth_type: "bearer", create: false });
});

it("enrolls Codex through its connection and round-trips execution mode", async () => {
  const codex = { ...work, name: "codex", provider: "chatgpt", auth_type: "codex-oauth", backend: "provider-cli", cli_kind: "codex", cli_cmd: "codex", session_reuse: true };
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [codex] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Edit provider"));
  expect((screen.getByLabelText("Provider type") as HTMLSelectElement).value).toBe("chatgpt-oauth");
  expect((screen.getByLabelText("Execution") as HTMLSelectElement).value).toBe("codex");
  fireEvent.click(screen.getByText("Save provider"));
  await screen.findByText("Provider saved");
  const native = JSON.parse(fetcher.mock.calls.find(c => c[0] === "/api/providers/save")![1].body);
  expect(native).toMatchObject({ provider: "chatgpt", backend: "provider-cli", cli_kind: "codex", cli_cmd: "codex", session_reuse: true, auth_type: "codex-oauth" });
  expect(native.api_key).toBeUndefined();

  fireEvent.click(screen.getByText("Edit provider"));
  fireEvent.change(screen.getByLabelText("Execution"), { target: { value: "http" } });
  fireEvent.click(screen.getByText("Save provider"));
  await waitFor(() => expect(fetcher.mock.calls.filter(c => c[0] === "/api/providers/save")).toHaveLength(2));
  const direct = JSON.parse(fetcher.mock.calls.filter(c => c[0] === "/api/providers/save")[1][1].body);
  expect(direct.backend).toBe("http");
  expect(direct.cli_kind).toBeUndefined();
  expect(direct.api_key).toBeUndefined();
});

it.each(["openai", "anthropic"])("clears Codex dispatch when an unattached connection becomes %s", async provider => {
  const codex = { ...work, name: "codex", model_count: 0, provider: "chatgpt", auth_type: "codex-oauth", backend: "provider-cli", cli_kind: "codex", cli_cmd: "codex", session_reuse: true };
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [codex] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Edit provider"));
  fireEvent.change(screen.getByLabelText("Provider type"), { target: { value: provider } });
  expect(screen.queryByLabelText("Execution")).toBeNull();
  fireEvent.click(screen.getByText("Save provider"));
  await screen.findByText("Provider saved");
  const saved = JSON.parse(fetcher.mock.calls.find(c => c[0] === "/api/providers/save")![1].body);
  expect(saved).toMatchObject({ provider, backend: "http", create: false });
  expect(saved.cli_kind).toBeUndefined();
  expect(saved.cli_cmd).toBeUndefined();
  expect(saved.session_reuse).toBeUndefined();
  expect(saved.api_key).toBeUndefined();
});

it("requires explicit deletion confirmation and keeps failed deletes visible", async () => {
  const fetcher = vi.fn(async (path: string) => path === "/api/providers/remove" ? reply({ error: "Save failed" }, false) : reply({ providers: [work] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Delete provider"));
  expect(screen.getByText(/2 attached model/)).toBeTruthy();
  fireEvent.click(screen.getByText("Cancel"));
  expect(fetcher).toHaveBeenCalledTimes(1);
  fireEvent.click(screen.getByText("Delete provider"));
  fireEvent.click(screen.getByText("Confirm delete"));
  await waitFor(() => expect(screen.getAllByText("Save failed").length).toBeGreaterThan(0));
  expect(screen.getByRole("dialog")).toBeTruthy();
  expect(screen.getByText("work")).toBeTruthy();
});

it("adds a model using the selected saved provider without resubmitting credentials", async () => {
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [work, { ...work, name: "personal" }] }));
  vi.stubGlobal("fetch", fetcher);
  const onDone = vi.fn();
  render(<AddProviderModel onDone={onDone} />);
  await screen.findByLabelText("Provider");
  fireEvent.change(screen.getByLabelText("Provider"), { target: { value: "personal" } });
  fireEvent.change(screen.getByLabelText("Model ID"), { target: { value: "example-model" } });
  fireEvent.click(screen.getByText("Add model"));
  await waitFor(() => expect(onDone).toHaveBeenCalledWith("Added example-model", true));
  const body = JSON.parse(fetcher.mock.calls.find(c => c[0] === "/api/models/add")![1].body);
  expect(body.args).toEqual(["personal:example-model", "https://work/v1", "example-model", "--registration", "personal"]);
});

it("shows load errors instead of claiming there are no providers", async () => {
  vi.stubGlobal("fetch", vi.fn().mockRejectedValue(new Error("Service unavailable")));
  render(<Providers />);
  await screen.findByText("Service unavailable");
  expect(screen.queryByText(/No providers configured/)).toBeNull();
});

it("lets a long discovered model keep its actual ID with a shorter local name", async () => {
  const provider = { ...work, name: "gui-live-local-8162" };
  const id = "unsloth/gemma-4-E2B-it-qat-GGUF:qat-UD-Q4_K_XL";
  const fetcher = vi.fn(async (path: string) => reply(path === "/api/providers/models" ?
    { details: [{ id }] } : { providers: [provider] }));
  vi.stubGlobal("fetch", fetcher);
  const onDone = vi.fn();
  render(<AddProviderModel onDone={onDone} />);
  fireEvent.click(await screen.findByText("Show models this provider offers"));
  fireEvent.click(await screen.findByText(id));
  expect(screen.getByRole("alert").textContent).toContain("Choose a shorter model name");
  expect((screen.getByText("Add model") as HTMLButtonElement).disabled).toBe(true);
  expect(fetcher.mock.calls.some(call => call[0] === "/api/models/add")).toBe(false);
  fireEvent.change(screen.getByLabelText("Name in Aimee"), { target: { value: "Gemma E2B" } });
  fireEvent.click(screen.getByText("Add model"));
  await waitFor(() => expect(onDone).toHaveBeenCalledWith(`Added ${id}`, true));
  const body = JSON.parse(fetcher.mock.calls.find(call => call[0] === "/api/models/add")![1].body);
  expect(body.args).toEqual(["Gemma E2B", provider.endpoint, id, "--registration", provider.name]);
});

it.each([
  ["a".repeat(63), true], ["a".repeat(64), false],
  ["é".repeat(31) + "a", true], ["é".repeat(32), false],
  ["🌿".repeat(15) + "abc", true], ["🌿".repeat(16), false],
])("validates model names against the backend UTF-8 boundary: %s", async (name, valid) => {
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [work] }));
  vi.stubGlobal("fetch", fetcher);
  render(<AddProviderModel onDone={() => {}} />);
  await screen.findByLabelText("Provider");
  fireEvent.change(screen.getByLabelText("Model ID"), { target: { value: "example" } });
  fireEvent.change(screen.getByLabelText("Name in Aimee"), { target: { value: name } });
  expect((screen.getByText("Add model") as HTMLButtonElement).disabled).toBe(!valid);
  if (valid) {
    fireEvent.click(screen.getByText("Add model"));
    await waitFor(() => expect(fetcher.mock.calls.some(call => call[0] === "/api/models/add")).toBe(true));
  } else {
    expect(screen.getByRole("alert").textContent).toContain("Choose a shorter model name");
    expect(fetcher.mock.calls.some(call => call[0] === "/api/models/add")).toBe(false);
  }
});

it("keeps model limits and price declarations on Models", async () => {
  const model = { name: "work:example", registration: "work", provider: "openai", model: "example", endpoint: work.endpoint, enabled: true,
    context_window: 10000, max_output: 2000, price_in_per_mtok: 0, price_in_declared: true };
  const fetcher = vi.fn(async (path: string) => reply(path === "/api/models" ? { models: [model] } : { status: "ok" }));
  vi.stubGlobal("fetch", fetcher);
  render(<Models />);
  fireEvent.click(await screen.findByText("Edit"));
  const input = screen.getByLabelText("input price ($/Mtok, blank = not stated)") as HTMLInputElement;
  expect(input.value).toBe("0");
  fireEvent.change(input, { target: { value: "" } });
  fireEvent.change(screen.getByLabelText("max output (tokens, blank = auto)"), { target: { value: "4096" } });
  fireEvent.click(screen.getByText("Save"));
  await waitFor(() => expect(screen.queryByRole("dialog")).toBeNull());
  const args = JSON.parse((fetcher.mock.calls as unknown as [string, RequestInit][]).find(c => c[0] === "/api/models/set")![1].body as string).args;
  expect(args[args.indexOf("--max-output") + 1]).toBe("4096");
  expect(args[args.indexOf("--price-in") + 1]).toBe("");
  expect(args).not.toContain("--endpoint");
});

it("discovers models from the selected connection", async () => {
  const fetcher = vi.fn(async (path: string) => reply(path === "/api/providers/models" ? { details: [{ id: "offered-model" }] } : { providers: [work] }));
  vi.stubGlobal("fetch", fetcher);
  render(<AddProviderModel onDone={() => {}} />);
  fireEvent.click(await screen.findByText("Show models this provider offers"));
  fireEvent.click(await screen.findByText("offered-model"));
  expect((screen.getByLabelText("Model ID") as HTMLInputElement).value).toBe("offered-model");
  expect(screen.getByText("context not published")).toBeTruthy();
});

it.each(["execution_error", "execution_message"])("shows the model probe's %s", async (field) => {
  const model = { name: "codex", provider: "chatgpt", model: "test-model", endpoint: "https://chatgpt.com/backend-api/codex", enabled: true };
  vi.stubGlobal("fetch", vi.fn(async (path: string) => reply(
    path === "/api/models" ? { models: [model] } :
    path === "/api/models/probe" ? { execution_ok: false, [field]: "provider returned HTTP 403" } : { status: "ok" }
  )));
  render(<Models />);
  fireEvent.click(await screen.findByText("Probe all"));
  await screen.findByText("provider returned HTTP 403");
  expect(screen.getByText("unavailable")).toBeTruthy();
});

it.each([
  { type: "claude-oauth", vendor: "claude", label: "Claude", needsCodeBack: true, url: "https://claude.ai/oauth" },
  { type: "chatgpt-oauth", vendor: "codex", label: "Codex", needsCodeBack: false, code: "ABCD-1234", url: "https://auth.openai.com/codex/device" },
  { type: "gemini-oauth", vendor: "gemini", label: "Gemini", needsCodeBack: true, url: "https://accounts.google.com/o/oauth2/auth" },
  { type: "vibe-oauth", vendor: "vibe", label: "Mistral Vibe", needsCodeBack: false, code: "VIBE-9K42", url: "https://auth.mistral.ai/device" },
])("adds $label OAuth provider with OAuth flow and hides API-key textboxes", async ({ type, vendor, label, needsCodeBack, code, url }) => {
  let releasePoll: (() => void) | null = null;
  const pollGate = needsCodeBack ? Promise.resolve() : new Promise<void>(resolve => { releasePoll = resolve; });
  const fetcher = vi.fn(async (path: string) => {
    if (path === "/api/providers") return reply({ providers: [] });
    if (path === "/api/models/oauth/start") return reply({ session: "sess-1", url, code, needs_code_back: needsCodeBack });
    if (path === "/api/models/oauth/code") return reply({ status: "ok" });
    if (path === "/api/models/oauth/poll") {
      await pollGate;
      return reply({ state: "authenticated", agent: vendor });
    }
    return reply({ status: "ok" });
  });
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  await screen.findByText(/No providers configured/);
  fireEvent.click(screen.getByText("+ Add provider"));
  const typeSelect = screen.getByLabelText("Provider type") as HTMLSelectElement;
  const options = Array.from(typeSelect.options).map(o => o.value);
  expect(options).toContain("claude-oauth");
  expect(options).toContain("chatgpt-oauth");
  expect(options).toContain("gemini-oauth");
  expect(options).toContain("vibe-oauth");
  expect(options).not.toContain("claude");
  expect(options).not.toContain("chatgpt");
  fireEvent.change(typeSelect, { target: { value: type } });

  // OAuth providers must not show irrelevant API textboxes.
  expect(screen.queryByLabelText("Endpoint")).toBeNull();
  expect(screen.queryByLabelText("Authentication")).toBeNull();
  expect(screen.queryByLabelText(/API key/i)).toBeNull();

  fireEvent.click(screen.getByText(`Sign in with ${label}`));
  await screen.findByText(url);
  if (code) expect(screen.getByText(code)).toBeTruthy();
  if (needsCodeBack) {
    fireEvent.change(screen.getByLabelText("Paste authorization code"), { target: { value: "auth-code-99" } });
    fireEvent.click(screen.getByText("Submit code"));
  } else {
    releasePoll?.();
  }
  await waitFor(() => expect(screen.queryByRole("dialog")).toBeNull());
  const startCall = fetcher.mock.calls.find(c => c[0] === "/api/models/oauth/start")!;
  expect(JSON.parse(startCall[1].body)).toEqual({ vendor });
  if (needsCodeBack) {
    const codeCall = fetcher.mock.calls.find(c => c[0] === "/api/models/oauth/code")!;
    expect(JSON.parse(codeCall[1].body)).toEqual({ vendor, session: "sess-1", code: "auth-code-99" });
  }
  const pollCall = fetcher.mock.calls.find(c => c[0] === "/api/models/oauth/poll")!;
  expect(JSON.parse(pollCall[1].body)).toEqual({ vendor, session: "sess-1" });
});

it("edits an existing Gemini OAuth provider without showing an API key field", async () => {
  const gemini = { ...work, name: "gemini", provider: "gemini", endpoint: "", auth_type: "gemini-oauth", backend: "provider-cli", cli_kind: "gemini", cli_cmd: "agy", session_reuse: true };
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [gemini] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Edit provider"));
  expect(screen.queryByLabelText(/API key/i)).toBeNull();
  expect(screen.queryByLabelText("Endpoint")).toBeNull();
  expect(screen.getByText("Re-authenticate with Gemini")).toBeTruthy();
});

it("edits an existing Mistral Vibe OAuth provider without showing an API key field", async () => {
  const vibe = { ...work, name: "vibe", provider: "mistral", endpoint: "", auth_type: "vibe-oauth", backend: "provider-cli", cli_kind: "vibe", cli_cmd: "vibe", session_reuse: true };
  const fetcher = vi.fn().mockResolvedValue(reply({ providers: [vibe] }));
  vi.stubGlobal("fetch", fetcher);
  render(<Providers />);
  fireEvent.click(await screen.findByText("Edit provider"));
  expect(screen.queryByLabelText(/API key/i)).toBeNull();
  expect(screen.queryByLabelText("Endpoint")).toBeNull();
  expect(screen.getByText("Re-authenticate with Mistral Vibe")).toBeTruthy();
});
