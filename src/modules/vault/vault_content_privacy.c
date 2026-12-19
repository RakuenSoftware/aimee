#include "vault_content_privacy.h"
#include "vault_crypto.h"
#include "vault_server_key.h"
#include "vault_service.h"
#include "request_context.h"
#include "util.h"
#include "cJSON.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#pragma weak request_context_get
extern cJSON *kb_service_command_context(void) __attribute__((weak));
#include <openssl/crypto.h>
#include <pthread.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEXT_MAX         (1024u * 1024u)
#define VALUE_MAX        (60u * 1024u)
#define REF_PREFIX       "[[vault:v1:"
#define REF_PREFIX_BYTES (sizeof(REF_PREFIX) - 1u)
#define REF_BYTES        (REF_PREFIX_BYTES + 36u + 2u)
/* Bounded recognizers, including explicit labels. They are deliberately local:
 * detection itself must not put raw input on the bus or call a model/provider. */
static const char *patterns[] = {
    "[^[:space:]<>\"'(),;:]+@[^[:space:]<>\"'(),;:]+",
    "(api[_-]?key|password|passwd|token|secret|credential|ssn|social[_. ]security|date[_. ]of[_. "
    "]birth|dob)[[:space:]]*[:=][[:space:]]*[^[:space:]]+",
    "(AKIA[0-9A-Z]{16}|ghp_[A-Za-z0-9]{10,}|github_pat_[A-Za-z0-9_]+)",
    "-----BEGIN[^\r\n]*PRIVATE KEY-----(.|[\r\n])*-----END[^\r\n]*PRIVATE KEY-----",
    "[0-9]{1,3}(\\.[0-9]{1,3}){3}",
    "[[:xdigit:]:]*:[[:xdigit:]:]*:[[:xdigit:]:]*",
    "[+]?[0-9][0-9 ()-]{7,}[0-9]",
    "(person[_ -]?name|full[_ -]?name|postal[_ -]?address|street[_ -]?address|passport([_ "
    "-]?(number|id))?)[[:space:]:=]+[^\r\n]+",
    "[0-9]{1,6}[[:space:]]+([A-Z][a-z]+[[:space:]]+){1,5}(Lane|Street|Road|Avenue|Drive|Way|Court|"
    "Ln|St|Rd|Ave)(,|[[:space:]])[^\r\n]*",
    "[A-Z][a-z]+([ -][A-Z][a-z]+){1,3}",
    "[0-9]{4}([ -][0-9]{4}){3}"};
static regex_t compiled[sizeof(patterns) / sizeof(patterns[0])];
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int ready;
static void initialize(void)
{
   ready = 1;
   for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); ++i)
      if (regcomp(&compiled[i], patterns[i], REG_EXTENDED | (i == 9 ? 0 : REG_ICASE)))
         ready = 0;
}
int vault_content_privacy_ready(void)
{
   pthread_once(&once, initialize);
   return ready ? 0 : -1;
}
static int uuid(const char *s)
{
   if (strlen(s) != 36)
      return 0;
   for (int i = 0; i < 36; ++i)
      if ((i == 8 || i == 13 || i == 18 || i == 23) ? s[i] != '-' : !isxdigit((unsigned char)s[i]))
         return 0;
   return 1;
}
static int locator(const char *s, size_t n)
{
   if (n != REF_BYTES || strncmp(s, REF_PREFIX, REF_PREFIX_BYTES) ||
       memcmp(s + REF_BYTES - 2, "]]", 2))
      return 0;
   char id[37];
   memcpy(id, s + REF_PREFIX_BYTES, 36);
   id[36] = 0;
   return uuid(id);
}
static int inside_uuid(const char *text, size_t start)
{
   size_t from = start >= 36 ? start - 35 : 0;
   for (size_t i = from; i <= start; ++i)
   {
      if (strlen(text + i) < 36)
         continue;
      char candidate[37];
      memcpy(candidate, text + i, 36);
      candidate[36] = 0;
      if (uuid(candidate) && start < i + 36)
         return 1;
   }
   return 0;
}
static int inside_locator(const char *text, size_t start)
{
   size_t from = start >= REF_BYTES ? start - REF_BYTES + 1 : 0;
   for (size_t i = from; i <= start; ++i)
      if (strlen(text + i) >= REF_BYTES && locator(text + i, REF_BYTES) && start < i + REF_BYTES)
         return 1;
   return 0;
}
/* Pattern 0 matches any token containing '@'. Require a real email shape so
 * GitHub Actions refs (actions/checkout@<sha>, actions/setup-go@v5),
 * versioned packages (pyright@1.1.413), and OCI digests (@sha256:...) are not
 * rewritten as [[vault:v1:...]] placeholders. Internationalized UTF-8 local
 * parts and domain labels (e.g. josé@例子.invalid) remain valid. */
static int valid_email(const char *s, size_t n)
{
   const char *at = memchr(s, '@', n);
   if (!at || at == s || at == s + n - 1)
      return 0;
   size_t local_len = (size_t)(at - s);
   const char *dom = at + 1;
   size_t dom_len = n - local_len - 1;
   if (memchr(dom, '@', dom_len) || memchr(s, '/', local_len))
      return 0;
   const char *last_dot = NULL;
   size_t label_len = 0;
   for (size_t i = 0; i < dom_len; ++i)
   {
      unsigned char c = (unsigned char)dom[i];
      if (c == '.')
      {
         if (label_len == 0 || dom[i - 1] == '-')
            return 0;
         last_dot = dom + i;
         label_len = 0;
         continue;
      }
      if (label_len == 0 && c == '-')
         return 0;
      if (!(isalnum(c) || c == '-' || c >= 0x80))
         return 0;
      ++label_len;
   }
   if (!last_dot || label_len < 2 || dom[dom_len - 1] == '-')
      return 0;
   const char *tld = last_dot + 1;
   size_t tld_len = (size_t)((dom + dom_len) - tld);
   for (size_t i = 0; i < tld_len; ++i)
   {
      unsigned char c = (unsigned char)tld[i];
      if (!(isalpha(c) || c >= 0x80))
         return 0;
   }
   return 1;
}
/* Pattern 9 matches capitalized word sequences as a bounded person-name
 * heuristic. Require whole-word boundaries on both ends so CamelCase terms
 * (e.g. GitHub Actions-side -> Git[[vault:v1:...]]-side), underscore
 * identifiers, and hyphenated compounds (e.g. Pull Request-side) are not
 * sliced mid-word into vault placeholders.
 *
 * Ordinary multi-word proper nouns, headings, and technical phrases ("Wild
 * Arms", "Proxmox Backup", "Pull Request", "Linux Kernel", "The Zephyrine")
 * must stay searchable plaintext rather than being vaulted into opaque
 * placeholders. Require at least one space, a positive person-name signal
 * (a recognized given name or a preceding honorific), and reject/trim
 * capitalized function words and common non-person nouns. Explicitly labeled
 * names (person_name=..., full_name=...) remain handled by pattern 7. */
static int valid_name_start(const char *text, size_t a)
{
   if (a == 0)
      return 1;
   unsigned char prev = (unsigned char)text[a - 1];
   if (isalnum(prev) || prev == '_')
      return 0;
   if (prev == '-' && a >= 2)
   {
      unsigned char before = (unsigned char)text[a - 2];
      if (isalnum(before) || before == '_')
         return 0;
   }
   return 1;
}
static int valid_name_end(const char *text, size_t n, size_t b)
{
   if (b >= n)
      return 1;
   unsigned char next = (unsigned char)text[b];
   if (isalnum(next) || next == '_')
      return 0;
   if (next == '-' && b + 1 < n)
   {
      unsigned char after = (unsigned char)text[b + 1];
      if (isalnum(after) || after == '_')
         return 0;
   }
   return 1;
}
static int sorted_word_contains(const char *const *table, size_t count, const char *word, size_t n)
{
   size_t lo = 0, hi = count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = strncmp(table[mid], word, n);
      if (cmp == 0)
      {
         if (table[mid][n] == '\0')
            return 1;
         cmp = 1;
      }
      if (cmp < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return 0;
}
static const char *const name_honorifics[] = {"Capt", "Col",  "Dame", "Dr",   "Gen", "Gov", "Hon",
                                              "Lady", "Lord", "Lt",   "Miss", "Mr",  "Mrs", "Ms",
                                              "Prof", "Rep",  "Rev",  "Sen",  "Sgt", "Sir"};
static const char *const name_non_person_words[] = {"A",
                                                    "About",
                                                    "Access",
                                                    "Account",
                                                    "Accounts",
                                                    "Action",
                                                    "Actions",
                                                    "Active",
                                                    "Adapter",
                                                    "Address",
                                                    "Admin",
                                                    "After",
                                                    "Agent",
                                                    "Agents",
                                                    "Aimee",
                                                    "Alert",
                                                    "Alerts",
                                                    "Alias",
                                                    "All",
                                                    "Alpha",
                                                    "Alpine",
                                                    "Also",
                                                    "Amazon",
                                                    "An",
                                                    "And",
                                                    "Ansible",
                                                    "Anthropic",
                                                    "Any",
                                                    "Api",
                                                    "App",
                                                    "Apple",
                                                    "Apps",
                                                    "April",
                                                    "Arch",
                                                    "Archive",
                                                    "Are",
                                                    "Args",
                                                    "Argument",
                                                    "Arguments",
                                                    "Arms",
                                                    "Array",
                                                    "Artifact",
                                                    "Artifacts",
                                                    "As",
                                                    "Asset",
                                                    "Async",
                                                    "At",
                                                    "Audit",
                                                    "August",
                                                    "Auth",
                                                    "Auto",
                                                    "Autumn",
                                                    "Backend",
                                                    "Backends",
                                                    "Backoff",
                                                    "Backup",
                                                    "Backups",
                                                    "Balancer",
                                                    "Band",
                                                    "Bank",
                                                    "Banks",
                                                    "Base",
                                                    "Baseline",
                                                    "Batch",
                                                    "Be",
                                                    "Bearer",
                                                    "Before",
                                                    "Bench",
                                                    "Benchmark",
                                                    "Beta",
                                                    "Between",
                                                    "Binary",
                                                    "Binding",
                                                    "Blob",
                                                    "Block",
                                                    "Body",
                                                    "Boot",
                                                    "Bootstrap",
                                                    "Both",
                                                    "Bound",
                                                    "Boundary",
                                                    "Box",
                                                    "Branch",
                                                    "Branches",
                                                    "Bridge",
                                                    "Brief",
                                                    "Broker",
                                                    "Browser",
                                                    "Bucket",
                                                    "Budget",
                                                    "Buffer",
                                                    "Bug",
                                                    "Bugs",
                                                    "Build",
                                                    "Builder",
                                                    "Builds",
                                                    "Bundle",
                                                    "Bundles",
                                                    "Bus",
                                                    "But",
                                                    "Button",
                                                    "By",
                                                    "Byte",
                                                    "Bytes",
                                                    "Cache",
                                                    "Caddy",
                                                    "Call",
                                                    "Callback",
                                                    "Caller",
                                                    "Can",
                                                    "Cancel",
                                                    "Cancelled",
                                                    "Capacity",
                                                    "Capture",
                                                    "Card",
                                                    "Cargo",
                                                    "Case",
                                                    "Catalog",
                                                    "Cause",
                                                    "Cell",
                                                    "Center",
                                                    "Central",
                                                    "Centre",
                                                    "Cert",
                                                    "Certbot",
                                                    "Certificate",
                                                    "Chain",
                                                    "Change",
                                                    "Changes",
                                                    "Channel",
                                                    "Channels",
                                                    "Chapter",
                                                    "Chart",
                                                    "Chat",
                                                    "Check",
                                                    "Checker",
                                                    "Checkout",
                                                    "Checkpoint",
                                                    "Checks",
                                                    "Child",
                                                    "Chrono",
                                                    "Chunk",
                                                    "Chunks",
                                                    "Cipher",
                                                    "City",
                                                    "Claim",
                                                    "Clang",
                                                    "Class",
                                                    "Clean",
                                                    "Cleanup",
                                                    "Cli",
                                                    "Client",
                                                    "Clients",
                                                    "Clock",
                                                    "Clone",
                                                    "Close",
                                                    "Cloud",
                                                    "Cloudflare",
                                                    "Cluster",
                                                    "Cmake",
                                                    "Code",
                                                    "Codec",
                                                    "Collection",
                                                    "Column",
                                                    "Columns",
                                                    "Command",
                                                    "Commands",
                                                    "Comment",
                                                    "Commit",
                                                    "Commits",
                                                    "Common",
                                                    "Compact",
                                                    "Compaction",
                                                    "Company",
                                                    "Compat",
                                                    "Compiler",
                                                    "Complete",
                                                    "Component",
                                                    "Compose",
                                                    "Compute",
                                                    "Conda",
                                                    "Config",
                                                    "Conflict",
                                                    "Connect",
                                                    "Connection",
                                                    "Connections",
                                                    "Console",
                                                    "Constant",
                                                    "Consumer",
                                                    "Container",
                                                    "Containers",
                                                    "Content",
                                                    "Context",
                                                    "Contract",
                                                    "Control",
                                                    "Controller",
                                                    "Cookie",
                                                    "Copy",
                                                    "Core",
                                                    "Corp",
                                                    "Corporation",
                                                    "Cost",
                                                    "Count",
                                                    "Counter",
                                                    "Counts",
                                                    "Cpu",
                                                    "Crash",
                                                    "Create",
                                                    "Credential",
                                                    "Credentials",
                                                    "Cron",
                                                    "Cross",
                                                    "Crypto",
                                                    "Current",
                                                    "Cursor",
                                                    "Custody",
                                                    "Custom",
                                                    "Cycle",
                                                    "Daemon",
                                                    "Daily",
                                                    "Dark",
                                                    "Dashboard",
                                                    "Data",
                                                    "Database",
                                                    "Datadog",
                                                    "Date",
                                                    "Day",
                                                    "Days",
                                                    "Deadline",
                                                    "Debian",
                                                    "Debug",
                                                    "December",
                                                    "Decode",
                                                    "Deepseek",
                                                    "Default",
                                                    "Defaults",
                                                    "Degradation",
                                                    "Delay",
                                                    "Delegate",
                                                    "Delegation",
                                                    "Delete",
                                                    "Delta",
                                                    "Demo",
                                                    "Department",
                                                    "Dependency",
                                                    "Deploy",
                                                    "Deployment",
                                                    "Depth",
                                                    "Description",
                                                    "Design",
                                                    "Desktop",
                                                    "Detail",
                                                    "Details",
                                                    "Detection",
                                                    "Dev",
                                                    "Device",
                                                    "Diagnostic",
                                                    "Diagnostics",
                                                    "Dialog",
                                                    "Did",
                                                    "Diff",
                                                    "Digest",
                                                    "Dir",
                                                    "Direct",
                                                    "Directive",
                                                    "Directory",
                                                    "Disable",
                                                    "Disc",
                                                    "Disk",
                                                    "Dispatch",
                                                    "Display",
                                                    "Division",
                                                    "Dns",
                                                    "Do",
                                                    "Doc",
                                                    "Docker",
                                                    "Docs",
                                                    "Document",
                                                    "Documents",
                                                    "Does",
                                                    "Domain",
                                                    "Done",
                                                    "Doorbell",
                                                    "Down",
                                                    "Download",
                                                    "Draft",
                                                    "Drain",
                                                    "Driver",
                                                    "Drop",
                                                    "Dump",
                                                    "Duplicate",
                                                    "Duration",
                                                    "Dynamic",
                                                    "Each",
                                                    "Earthbound",
                                                    "East",
                                                    "Edge",
                                                    "Edges",
                                                    "Edit",
                                                    "Edition",
                                                    "Editor",
                                                    "Effort",
                                                    "Egress",
                                                    "Either",
                                                    "Element",
                                                    "Email",
                                                    "Embed",
                                                    "Embedder",
                                                    "Embedding",
                                                    "Embeddings",
                                                    "Empty",
                                                    "Enable",
                                                    "Encode",
                                                    "Encrypt",
                                                    "End",
                                                    "Endpoint",
                                                    "Endpoints",
                                                    "Engine",
                                                    "Entity",
                                                    "Entries",
                                                    "Entry",
                                                    "Enum",
                                                    "Env",
                                                    "Environment",
                                                    "Epic",
                                                    "Episode",
                                                    "Episodes",
                                                    "Epoch",
                                                    "Error",
                                                    "Errors",
                                                    "Eval",
                                                    "Event",
                                                    "Events",
                                                    "Every",
                                                    "Evidence",
                                                    "Example",
                                                    "Examples",
                                                    "Exception",
                                                    "Exec",
                                                    "Execution",
                                                    "Exit",
                                                    "Export",
                                                    "Extension",
                                                    "External",
                                                    "Extra",
                                                    "Extraction",
                                                    "Fact",
                                                    "Factory",
                                                    "Facts",
                                                    "Fail",
                                                    "Failure",
                                                    "Failures",
                                                    "Fallback",
                                                    "Fantasy",
                                                    "Feature",
                                                    "Features",
                                                    "February",
                                                    "Fedora",
                                                    "Feed",
                                                    "Feedback",
                                                    "Fetch",
                                                    "Field",
                                                    "Fields",
                                                    "File",
                                                    "Files",
                                                    "Filter",
                                                    "Filters",
                                                    "Final",
                                                    "Finding",
                                                    "Findings",
                                                    "Firewall",
                                                    "First",
                                                    "Fix",
                                                    "Fixes",
                                                    "Fixture",
                                                    "Fixtures",
                                                    "Flag",
                                                    "Flags",
                                                    "Flake",
                                                    "Flash",
                                                    "Flight",
                                                    "Flow",
                                                    "Flush",
                                                    "Folder",
                                                    "Font",
                                                    "Footer",
                                                    "For",
                                                    "Force",
                                                    "Fork",
                                                    "Form",
                                                    "Format",
                                                    "Forward",
                                                    "Foundation",
                                                    "Frame",
                                                    "Frames",
                                                    "Framework",
                                                    "Free",
                                                    "Friday",
                                                    "From",
                                                    "Front",
                                                    "Frontend",
                                                    "Full",
                                                    "Function",
                                                    "Functions",
                                                    "Game",
                                                    "Gap",
                                                    "Gaps",
                                                    "Gate",
                                                    "Gates",
                                                    "Gateway",
                                                    "Gcc",
                                                    "Gemini",
                                                    "General",
                                                    "Generation",
                                                    "Generic",
                                                    "Get",
                                                    "Git",
                                                    "Github",
                                                    "Gitlab",
                                                    "Global",
                                                    "Goal",
                                                    "Goals",
                                                    "Google",
                                                    "Gossip",
                                                    "Governance",
                                                    "Gpu",
                                                    "Grafana",
                                                    "Graph",
                                                    "Graphql",
                                                    "Grid",
                                                    "Group",
                                                    "Groups",
                                                    "Growth",
                                                    "Grpc",
                                                    "Guard",
                                                    "Guardrail",
                                                    "Guest",
                                                    "Guide",
                                                    "Had",
                                                    "Haiku",
                                                    "Handler",
                                                    "Handlers",
                                                    "Handoff",
                                                    "Handshake",
                                                    "Hardening",
                                                    "Hardware",
                                                    "Has",
                                                    "Hash",
                                                    "Have",
                                                    "He",
                                                    "Head",
                                                    "Header",
                                                    "Headers",
                                                    "Heading",
                                                    "Health",
                                                    "Heap",
                                                    "Heartbeat",
                                                    "Height",
                                                    "Helm",
                                                    "Help",
                                                    "Helper",
                                                    "Helpers",
                                                    "Her",
                                                    "Here",
                                                    "Him",
                                                    "His",
                                                    "History",
                                                    "Hit",
                                                    "Hits",
                                                    "Home",
                                                    "Hook",
                                                    "Hooks",
                                                    "Host",
                                                    "Hostname",
                                                    "Hosts",
                                                    "Hotspot",
                                                    "Hour",
                                                    "Hours",
                                                    "How",
                                                    "Http",
                                                    "Https",
                                                    "Hub",
                                                    "Hybrid",
                                                    "I",
                                                    "Icon",
                                                    "Id",
                                                    "Ide",
                                                    "Idempotency",
                                                    "Identifier",
                                                    "Identity",
                                                    "Idle",
                                                    "Ids",
                                                    "If",
                                                    "Image",
                                                    "Images",
                                                    "Import",
                                                    "Improvement",
                                                    "In",
                                                    "Inbox",
                                                    "Inc",
                                                    "Index",
                                                    "Indexes",
                                                    "Indexing",
                                                    "Info",
                                                    "Infra",
                                                    "Ingest",
                                                    "Ingestion",
                                                    "Ingress",
                                                    "Init",
                                                    "Initial",
                                                    "Inline",
                                                    "Input",
                                                    "Inputs",
                                                    "Insert",
                                                    "Install",
                                                    "Installation",
                                                    "Instance",
                                                    "Instances",
                                                    "Institute",
                                                    "Instruct",
                                                    "Instruction",
                                                    "Instructions",
                                                    "Intake",
                                                    "Integer",
                                                    "Integration",
                                                    "Integrity",
                                                    "Intent",
                                                    "Interface",
                                                    "Internal",
                                                    "Interrupt",
                                                    "Interval",
                                                    "Into",
                                                    "Invalid",
                                                    "Invariant",
                                                    "Inventory",
                                                    "Invoke",
                                                    "Io",
                                                    "Ip",
                                                    "Is",
                                                    "Issue",
                                                    "Issues",
                                                    "It",
                                                    "Item",
                                                    "Items",
                                                    "Iteration",
                                                    "Its",
                                                    "Jaeger",
                                                    "January",
                                                    "Job",
                                                    "Jobs",
                                                    "Join",
                                                    "Journal",
                                                    "Json",
                                                    "Jsonl",
                                                    "July",
                                                    "June",
                                                    "Just",
                                                    "Kafka",
                                                    "Kernel",
                                                    "Key",
                                                    "Keyring",
                                                    "Keys",
                                                    "Keyword",
                                                    "Keywords",
                                                    "Kind",
                                                    "Kinds",
                                                    "Knowledge",
                                                    "Kubernetes",
                                                    "Lab",
                                                    "Label",
                                                    "Labels",
                                                    "Laboratory",
                                                    "Labs",
                                                    "Lag",
                                                    "Language",
                                                    "Large",
                                                    "Last",
                                                    "Latency",
                                                    "Latest",
                                                    "Launch",
                                                    "Layer",
                                                    "Layers",
                                                    "Layout",
                                                    "Lazy",
                                                    "Leader",
                                                    "Leaf",
                                                    "Leak",
                                                    "Lease",
                                                    "Left",
                                                    "Legacy",
                                                    "Legend",
                                                    "Legends",
                                                    "Length",
                                                    "Letsencrypt",
                                                    "Level",
                                                    "Levels",
                                                    "Lexer",
                                                    "Lexical",
                                                    "Lexicon",
                                                    "Lib",
                                                    "Library",
                                                    "License",
                                                    "Lifecycle",
                                                    "Light",
                                                    "Limit",
                                                    "Limits",
                                                    "Line",
                                                    "Lineage",
                                                    "Lines",
                                                    "Link",
                                                    "Linker",
                                                    "Links",
                                                    "Lint",
                                                    "Linter",
                                                    "Linux",
                                                    "List",
                                                    "Listener",
                                                    "Lite",
                                                    "Live",
                                                    "Liveness",
                                                    "Llama",
                                                    "Llc",
                                                    "Llm",
                                                    "Llvm",
                                                    "Load",
                                                    "Loader",
                                                    "Loading",
                                                    "Local",
                                                    "Locale",
                                                    "Location",
                                                    "Locator",
                                                    "Lock",
                                                    "Log",
                                                    "Logger",
                                                    "Logging",
                                                    "Logic",
                                                    "Login",
                                                    "Logs",
                                                    "Long",
                                                    "Lookup",
                                                    "Loop",
                                                    "Loopback",
                                                    "Loss",
                                                    "Low",
                                                    "Lower",
                                                    "Lsp",
                                                    "Ltd",
                                                    "Luks",
                                                    "Lxc",
                                                    "Machine",
                                                    "Macro",
                                                    "Magic",
                                                    "Mail",
                                                    "Main",
                                                    "Major",
                                                    "Manager",
                                                    "Manifest",
                                                    "Manifests",
                                                    "Manual",
                                                    "Map",
                                                    "Mapping",
                                                    "Maps",
                                                    "March",
                                                    "Margin",
                                                    "Mark",
                                                    "Markdown",
                                                    "Marker",
                                                    "Mask",
                                                    "Master",
                                                    "Match",
                                                    "Matches",
                                                    "Matrix",
                                                    "Max",
                                                    "May",
                                                    "Mcp",
                                                    "Media",
                                                    "Medium",
                                                    "Member",
                                                    "Members",
                                                    "Memory",
                                                    "Menu",
                                                    "Merge",
                                                    "Mesh",
                                                    "Message",
                                                    "Messages",
                                                    "Messaging",
                                                    "Meta",
                                                    "Metadata",
                                                    "Method",
                                                    "Methods",
                                                    "Metric",
                                                    "Metrics",
                                                    "Microsoft",
                                                    "Middleware",
                                                    "Migration",
                                                    "Milestone",
                                                    "Min",
                                                    "Mini",
                                                    "MiniMax",
                                                    "Minimax",
                                                    "Minimum",
                                                    "Minor",
                                                    "Minute",
                                                    "Minutes",
                                                    "Mirror",
                                                    "Miss",
                                                    "Mistral",
                                                    "Mixed",
                                                    "Mmap",
                                                    "Mock",
                                                    "Mode",
                                                    "Model",
                                                    "Models",
                                                    "Module",
                                                    "Modules",
                                                    "Monday",
                                                    "Monitor",
                                                    "Monitoring",
                                                    "Month",
                                                    "More",
                                                    "Most",
                                                    "Mount",
                                                    "Mounts",
                                                    "Mtls",
                                                    "Multi",
                                                    "Must",
                                                    "Mutation",
                                                    "Mutations",
                                                    "Mutex",
                                                    "My",
                                                    "Name",
                                                    "Names",
                                                    "Namespace",
                                                    "Namespaces",
                                                    "Nano",
                                                    "Native",
                                                    "Nav",
                                                    "Neither",
                                                    "Net",
                                                    "Network",
                                                    "New",
                                                    "Next",
                                                    "Nginx",
                                                    "Nil",
                                                    "Nintendo",
                                                    "No",
                                                    "Node",
                                                    "Nodes",
                                                    "Noise",
                                                    "None",
                                                    "Nor",
                                                    "Normal",
                                                    "North",
                                                    "Not",
                                                    "Note",
                                                    "Notes",
                                                    "Notice",
                                                    "Notification",
                                                    "Notify",
                                                    "November",
                                                    "Now",
                                                    "Npm",
                                                    "Null",
                                                    "Number",
                                                    "Numbers",
                                                    "Object",
                                                    "Objects",
                                                    "Observer",
                                                    "Oci",
                                                    "October",
                                                    "Of",
                                                    "Off",
                                                    "Offline",
                                                    "Offset",
                                                    "Oidc",
                                                    "Ok",
                                                    "Old",
                                                    "On",
                                                    "Once",
                                                    "One",
                                                    "Online",
                                                    "Only",
                                                    "Ontology",
                                                    "Op",
                                                    "Opaque",
                                                    "Open",
                                                    "OpenCode",
                                                    "Openai",
                                                    "Opencode",
                                                    "Openssh",
                                                    "Operation",
                                                    "Operations",
                                                    "Operator",
                                                    "Ops",
                                                    "Option",
                                                    "Options",
                                                    "Opus",
                                                    "Or",
                                                    "Order",
                                                    "Org",
                                                    "Organization",
                                                    "Origin",
                                                    "Orphan",
                                                    "Other",
                                                    "Otlp",
                                                    "Our",
                                                    "Ouroboros",
                                                    "Out",
                                                    "Outbound",
                                                    "Outcome",
                                                    "Output",
                                                    "Outputs",
                                                    "Over",
                                                    "Overflow",
                                                    "Overhead",
                                                    "Overlap",
                                                    "Override",
                                                    "Overview",
                                                    "Own",
                                                    "Owner",
                                                    "Ownership",
                                                    "Pacing",
                                                    "Package",
                                                    "Packages",
                                                    "Packaging",
                                                    "Packet",
                                                    "Padding",
                                                    "Page",
                                                    "Pages",
                                                    "Pair",
                                                    "Panel",
                                                    "Panic",
                                                    "Parallel",
                                                    "Param",
                                                    "Parameter",
                                                    "Parameters",
                                                    "Params",
                                                    "Parent",
                                                    "Parity",
                                                    "Park",
                                                    "Parser",
                                                    "Part",
                                                    "Partial",
                                                    "Partition",
                                                    "Parts",
                                                    "Pass",
                                                    "Password",
                                                    "Patch",
                                                    "Path",
                                                    "Paths",
                                                    "Pattern",
                                                    "Patterns",
                                                    "Pause",
                                                    "Payload",
                                                    "Payloads",
                                                    "Peer",
                                                    "Peers",
                                                    "Pending",
                                                    "Per",
                                                    "Perf",
                                                    "Performance",
                                                    "Period",
                                                    "Permission",
                                                    "Permissions",
                                                    "Personal",
                                                    "Phase",
                                                    "Phases",
                                                    "Phone",
                                                    "Pid",
                                                    "Pii",
                                                    "Pin",
                                                    "Ping",
                                                    "Pip",
                                                    "Pipe",
                                                    "Pipeline",
                                                    "Pipelines",
                                                    "Pkce",
                                                    "Pkg",
                                                    "Plaintext",
                                                    "Plan",
                                                    "Plane",
                                                    "Platform",
                                                    "Playstation",
                                                    "Plugin",
                                                    "Plugins",
                                                    "Plus",
                                                    "Pnpm",
                                                    "Pod",
                                                    "Poetry",
                                                    "Point",
                                                    "Pointer",
                                                    "Points",
                                                    "Policy",
                                                    "Poll",
                                                    "Polling",
                                                    "Pool",
                                                    "Pools",
                                                    "Port",
                                                    "Ports",
                                                    "Position",
                                                    "Post",
                                                    "Postgres",
                                                    "Power",
                                                    "Pre",
                                                    "Prefix",
                                                    "Preview",
                                                    "Previous",
                                                    "Primary",
                                                    "Primitive",
                                                    "Primitives",
                                                    "Principal",
                                                    "Principals",
                                                    "Priority",
                                                    "Privacy",
                                                    "Private",
                                                    "Pro",
                                                    "Probe",
                                                    "Probes",
                                                    "Problem",
                                                    "Problems",
                                                    "Proc",
                                                    "Procedure",
                                                    "Process",
                                                    "Processing",
                                                    "Processor",
                                                    "Prod",
                                                    "Product",
                                                    "Production",
                                                    "Profile",
                                                    "Profiles",
                                                    "Progress",
                                                    "Project",
                                                    "Projects",
                                                    "Prometheus",
                                                    "Promotion",
                                                    "Prompt",
                                                    "Prompts",
                                                    "Proof",
                                                    "Property",
                                                    "Protection",
                                                    "Protocol",
                                                    "Protocols",
                                                    "Provider",
                                                    "Providers",
                                                    "Proxmox",
                                                    "Proxy",
                                                    "Prune",
                                                    "Public",
                                                    "Publish",
                                                    "Pull",
                                                    "Purge",
                                                    "Push",
                                                    "Python",
                                                    "Qdrant",
                                                    "Quality",
                                                    "Queries",
                                                    "Query",
                                                    "Quest",
                                                    "Question",
                                                    "Questions",
                                                    "Queue",
                                                    "Quick",
                                                    "Quota",
                                                    "Quote",
                                                    "Qwen",
                                                    "Race",
                                                    "Radiance",
                                                    "Ram",
                                                    "Random",
                                                    "Range",
                                                    "Rank",
                                                    "Ranking",
                                                    "Rate",
                                                    "Ratio",
                                                    "Raw",
                                                    "Read",
                                                    "Reader",
                                                    "Ready",
                                                    "Real",
                                                    "Reason",
                                                    "Rebase",
                                                    "Rebuild",
                                                    "Recall",
                                                    "Receipt",
                                                    "Recent",
                                                    "Recipient",
                                                    "Recognizer",
                                                    "Record",
                                                    "Records",
                                                    "Recovery",
                                                    "Redb",
                                                    "Redirect",
                                                    "Redis",
                                                    "Ref",
                                                    "Reference",
                                                    "References",
                                                    "Refresh",
                                                    "Refs",
                                                    "Regex",
                                                    "Region",
                                                    "Regions",
                                                    "Registry",
                                                    "Regression",
                                                    "Relation",
                                                    "Relations",
                                                    "Relay",
                                                    "Release",
                                                    "Releases",
                                                    "Relevance",
                                                    "Reliability",
                                                    "Reload",
                                                    "Remote",
                                                    "Remove",
                                                    "Render",
                                                    "Rendezvous",
                                                    "Repair",
                                                    "Replay",
                                                    "Reply",
                                                    "Repo",
                                                    "Report",
                                                    "Reports",
                                                    "Repos",
                                                    "Repository",
                                                    "Request",
                                                    "Requests",
                                                    "Rerun",
                                                    "Reset",
                                                    "Resolution",
                                                    "Resolver",
                                                    "Resource",
                                                    "Resources",
                                                    "Response",
                                                    "Responses",
                                                    "Rest",
                                                    "Restart",
                                                    "Restore",
                                                    "Result",
                                                    "Results",
                                                    "Resume",
                                                    "Retail",
                                                    "Retention",
                                                    "Retries",
                                                    "Retrieval",
                                                    "Retry",
                                                    "Return",
                                                    "Reverse",
                                                    "Revert",
                                                    "Review",
                                                    "Revision",
                                                    "Rewrite",
                                                    "Right",
                                                    "Ring",
                                                    "Risk",
                                                    "Roadmap",
                                                    "Role",
                                                    "Roles",
                                                    "Rollback",
                                                    "Room",
                                                    "Root",
                                                    "Roots",
                                                    "Rotation",
                                                    "Round",
                                                    "Route",
                                                    "Router",
                                                    "Routes",
                                                    "Routing",
                                                    "Row",
                                                    "Rows",
                                                    "Rule",
                                                    "Rules",
                                                    "Run",
                                                    "Runner",
                                                    "Runners",
                                                    "Runs",
                                                    "Runtime",
                                                    "Rust",
                                                    "Safe",
                                                    "Safety",
                                                    "Saga",
                                                    "Same",
                                                    "Sample",
                                                    "Sandbox",
                                                    "Sanity",
                                                    "Saturday",
                                                    "Save",
                                                    "Scale",
                                                    "Scan",
                                                    "Scanning",
                                                    "Schedule",
                                                    "Schema",
                                                    "Schemas",
                                                    "Scope",
                                                    "Scopes",
                                                    "Score",
                                                    "Scores",
                                                    "Scoring",
                                                    "Scratch",
                                                    "Screen",
                                                    "Screening",
                                                    "Script",
                                                    "Scripts",
                                                    "Scroll",
                                                    "Seal",
                                                    "Search",
                                                    "Searches",
                                                    "Second",
                                                    "Secondary",
                                                    "Seconds",
                                                    "Secret",
                                                    "Secrets",
                                                    "Section",
                                                    "Sections",
                                                    "Secure",
                                                    "Security",
                                                    "See",
                                                    "Seed",
                                                    "Segment",
                                                    "Select",
                                                    "Selection",
                                                    "Self",
                                                    "Semantic",
                                                    "Semver",
                                                    "Send",
                                                    "Sender",
                                                    "Sensitive",
                                                    "Sentence",
                                                    "Sentry",
                                                    "September",
                                                    "Sequence",
                                                    "Serial",
                                                    "Server",
                                                    "Servers",
                                                    "Service",
                                                    "Services",
                                                    "Session",
                                                    "Sessions",
                                                    "Set",
                                                    "Sets",
                                                    "Setting",
                                                    "Settings",
                                                    "Setup",
                                                    "Sha",
                                                    "Shadow",
                                                    "Shape",
                                                    "Shard",
                                                    "Share",
                                                    "Shared",
                                                    "She",
                                                    "Shell",
                                                    "Shift",
                                                    "Short",
                                                    "Should",
                                                    "Shutdown",
                                                    "Side",
                                                    "Sidecar",
                                                    "Sign",
                                                    "Signal",
                                                    "Signature",
                                                    "Silent",
                                                    "Simple",
                                                    "Since",
                                                    "Single",
                                                    "Sink",
                                                    "Site",
                                                    "Size",
                                                    "Sizes",
                                                    "Skill",
                                                    "Skills",
                                                    "Skip",
                                                    "Sleep",
                                                    "Slice",
                                                    "Slide",
                                                    "Slim",
                                                    "Slot",
                                                    "Slots",
                                                    "Slow",
                                                    "Slug",
                                                    "Small",
                                                    "Smoke",
                                                    "Smooth",
                                                    "Smoothllm",
                                                    "Snapshot",
                                                    "Snapshots",
                                                    "Snippet",
                                                    "So",
                                                    "Socket",
                                                    "Sockets",
                                                    "Soft",
                                                    "Software",
                                                    "Solutions",
                                                    "Some",
                                                    "Sonnet",
                                                    "Sort",
                                                    "Source",
                                                    "Sources",
                                                    "South",
                                                    "Space",
                                                    "Spam",
                                                    "Span",
                                                    "Spans",
                                                    "Spawn",
                                                    "Spec",
                                                    "Specs",
                                                    "Speed",
                                                    "Split",
                                                    "Spring",
                                                    "Sprint",
                                                    "Sql",
                                                    "Sqlite",
                                                    "Squash",
                                                    "Sse",
                                                    "Ssh",
                                                    "Ssl",
                                                    "Ssn",
                                                    "Stable",
                                                    "Stack",
                                                    "Stacks",
                                                    "Stage",
                                                    "Stages",
                                                    "Stale",
                                                    "Stall",
                                                    "Standalone",
                                                    "Standard",
                                                    "Standby",
                                                    "Start",
                                                    "Startup",
                                                    "Stat",
                                                    "State",
                                                    "Statement",
                                                    "States",
                                                    "Static",
                                                    "Stats",
                                                    "Status",
                                                    "Statuses",
                                                    "Stderr",
                                                    "Stdin",
                                                    "Stdout",
                                                    "Step",
                                                    "Steps",
                                                    "Stop",
                                                    "Storage",
                                                    "Store",
                                                    "Stores",
                                                    "Story",
                                                    "Strategy",
                                                    "Stream",
                                                    "Streaming",
                                                    "Streams",
                                                    "Street",
                                                    "Strict",
                                                    "String",
                                                    "Strings",
                                                    "Struct",
                                                    "Structure",
                                                    "Stub",
                                                    "Studio",
                                                    "Studios",
                                                    "Style",
                                                    "Sub",
                                                    "Subagent",
                                                    "Subcommand",
                                                    "Subject",
                                                    "Subjects",
                                                    "Submit",
                                                    "Subnet",
                                                    "Subscriber",
                                                    "Subset",
                                                    "Success",
                                                    "Such",
                                                    "Suffix",
                                                    "Suite",
                                                    "Summary",
                                                    "Summer",
                                                    "Sunday",
                                                    "Super",
                                                    "Supervisor",
                                                    "Support",
                                                    "Surface",
                                                    "Swap",
                                                    "Swarm",
                                                    "Sweep",
                                                    "Swift",
                                                    "Switch",
                                                    "Symbol",
                                                    "Symbols",
                                                    "Symlink",
                                                    "Sync",
                                                    "Syntax",
                                                    "Synth",
                                                    "Synthesis",
                                                    "System",
                                                    "Systemd",
                                                    "Systems",
                                                    "Tab",
                                                    "Table",
                                                    "Tables",
                                                    "Tag",
                                                    "Tags",
                                                    "Tail",
                                                    "Tailscale",
                                                    "Target",
                                                    "Targets",
                                                    "Task",
                                                    "Tasks",
                                                    "Tcp",
                                                    "Team",
                                                    "Teams",
                                                    "Tech",
                                                    "Technical",
                                                    "Technologies",
                                                    "Technology",
                                                    "Telemetry",
                                                    "Temp",
                                                    "Template",
                                                    "Templates",
                                                    "Temporary",
                                                    "Tenant",
                                                    "Tenants",
                                                    "Term",
                                                    "Terminal",
                                                    "Terms",
                                                    "Terraform",
                                                    "Test",
                                                    "Testing",
                                                    "Tests",
                                                    "Text",
                                                    "Than",
                                                    "That",
                                                    "The",
                                                    "Their",
                                                    "Them",
                                                    "Theme",
                                                    "Then",
                                                    "There",
                                                    "These",
                                                    "They",
                                                    "Thinking",
                                                    "This",
                                                    "Those",
                                                    "Thread",
                                                    "Threads",
                                                    "Three",
                                                    "Threshold",
                                                    "Throttle",
                                                    "Through",
                                                    "Throughput",
                                                    "Thursday",
                                                    "Ticket",
                                                    "Tier",
                                                    "Tile",
                                                    "Time",
                                                    "Timeline",
                                                    "Timeout",
                                                    "Timeouts",
                                                    "Timer",
                                                    "Times",
                                                    "Timestamp",
                                                    "Timestamps",
                                                    "Title",
                                                    "Tls",
                                                    "Tmp",
                                                    "To",
                                                    "Todo",
                                                    "Toggle",
                                                    "Token",
                                                    "Tokens",
                                                    "Too",
                                                    "Tool",
                                                    "Tools",
                                                    "Top",
                                                    "Topic",
                                                    "Topics",
                                                    "Total",
                                                    "Trace",
                                                    "Track",
                                                    "Tracker",
                                                    "Tracking",
                                                    "Traffic",
                                                    "Trailer",
                                                    "Trailers",
                                                    "Transaction",
                                                    "Transcript",
                                                    "Transfer",
                                                    "Transform",
                                                    "Transition",
                                                    "Transport",
                                                    "Tree",
                                                    "Trees",
                                                    "Trigger",
                                                    "Trim",
                                                    "Trip",
                                                    "True",
                                                    "Trust",
                                                    "Ttl",
                                                    "Tuesday",
                                                    "Tunnel",
                                                    "Tuple",
                                                    "Turbo",
                                                    "Turn",
                                                    "Turns",
                                                    "Two",
                                                    "Type",
                                                    "Typed",
                                                    "Types",
                                                    "Ubuntu",
                                                    "Udp",
                                                    "Ui",
                                                    "Uid",
                                                    "Ultra",
                                                    "Under",
                                                    "Unit",
                                                    "Units",
                                                    "University",
                                                    "Unix",
                                                    "Unknown",
                                                    "Until",
                                                    "Up",
                                                    "Update",
                                                    "Updates",
                                                    "Upgrade",
                                                    "Upload",
                                                    "Upon",
                                                    "Upper",
                                                    "Upstream",
                                                    "Uri",
                                                    "Url",
                                                    "Urls",
                                                    "Us",
                                                    "Usage",
                                                    "Use",
                                                    "Used",
                                                    "User",
                                                    "Users",
                                                    "Using",
                                                    "Utf",
                                                    "Util",
                                                    "Utility",
                                                    "Utils",
                                                    "Uuid",
                                                    "Uuids",
                                                    "Vagrant",
                                                    "Valid",
                                                    "Validation",
                                                    "Value",
                                                    "Values",
                                                    "Var",
                                                    "Variable",
                                                    "Variant",
                                                    "Vars",
                                                    "Vault",
                                                    "Vector",
                                                    "Vectors",
                                                    "Vendor",
                                                    "Verb",
                                                    "Verdict",
                                                    "Verification",
                                                    "Verifier",
                                                    "Verify",
                                                    "Version",
                                                    "Versions",
                                                    "Vertex",
                                                    "Very",
                                                    "Via",
                                                    "Video",
                                                    "View",
                                                    "Views",
                                                    "Virtual",
                                                    "Visual",
                                                    "Vm",
                                                    "Volume",
                                                    "Volumes",
                                                    "Wait",
                                                    "Waiter",
                                                    "Waiters",
                                                    "Wake",
                                                    "Wakeup",
                                                    "Wal",
                                                    "Walkthrough",
                                                    "War",
                                                    "Warn",
                                                    "Warning",
                                                    "Warnings",
                                                    "Wars",
                                                    "Was",
                                                    "Watch",
                                                    "Watcher",
                                                    "Way",
                                                    "We",
                                                    "Web",
                                                    "Webhook",
                                                    "Websocket",
                                                    "Wednesday",
                                                    "Week",
                                                    "Weight",
                                                    "Were",
                                                    "West",
                                                    "What",
                                                    "When",
                                                    "Where",
                                                    "Which",
                                                    "While",
                                                    "Whitelist",
                                                    "Who",
                                                    "Whom",
                                                    "Whose",
                                                    "Why",
                                                    "Width",
                                                    "Wild",
                                                    "Will",
                                                    "Window",
                                                    "Windows",
                                                    "Winter",
                                                    "Wire",
                                                    "Wireguard",
                                                    "With",
                                                    "Within",
                                                    "Without",
                                                    "Witness",
                                                    "Word",
                                                    "Words",
                                                    "Work",
                                                    "Worker",
                                                    "Workers",
                                                    "Workflow",
                                                    "Workflows",
                                                    "Working",
                                                    "Works",
                                                    "Workspace",
                                                    "Workspaces",
                                                    "Workstream",
                                                    "Worktree",
                                                    "Worktrees",
                                                    "World",
                                                    "Worm",
                                                    "Would",
                                                    "Wrap",
                                                    "Wrapper",
                                                    "Write",
                                                    "Writer",
                                                    "Writes",
                                                    "Xenosaga",
                                                    "Xml",
                                                    "Yaml",
                                                    "Yarn",
                                                    "Year",
                                                    "Years",
                                                    "Yet",
                                                    "You",
                                                    "Your",
                                                    "Zero",
                                                    "Zipkin",
                                                    "Zone",
                                                    "Zones"};
static const char *const name_given_names[] = {
    "Aaron",       "Abigail",    "Abraham",    "Ada",         "Adam",       "Addison",
    "Adelaide",    "Adele",      "Adrian",     "Adriana",     "Adrienne",   "Agatha",
    "Agnes",       "Ahmad",      "Ahmed",      "Aida",        "Aidan",      "Aiden",
    "Aileen",      "Aisha",      "Ajay",       "Akira",       "Alan",       "Alana",
    "Albert",      "Alberto",    "Alec",       "Alejandro",   "Aleksander", "Alena",
    "Alex",        "Alexa",      "Alexander",  "Alexandra",   "Alexandre",  "Alexandria",
    "Alexei",      "Alexis",     "Alfonso",    "Alfred",      "Alfredo",    "Ali",
    "Alice",       "Alicia",     "Alina",      "Alisa",       "Alisha",     "Alison",
    "Alistair",    "Allan",      "Allen",      "Allison",     "Alma",       "Alvaro",
    "Alvin",       "Alyssa",     "Amalia",     "Amanda",      "Amara",      "Amelia",
    "Amelie",      "Amin",       "Amina",      "Amir",        "Amira",      "Amit",
    "Amos",        "Amy",        "Ana",        "Ananya",      "Anastasia",  "Anders",
    "Andre",       "Andrea",     "Andreas",    "Andrei",      "Andres",     "Andrew",
    "Andrey",      "Andy",       "Angela",     "Angelica",    "Angelina",   "Angelo",
    "Angie",       "Anika",      "Anil",       "Anita",       "Anja",       "Anjali",
    "Ann",         "Anna",       "Annabel",    "Annabelle",   "Anne",       "Annette",
    "Annie",       "Anthony",    "Antoine",    "Anton",       "Antonia",    "Antonio",
    "Anya",        "Arjun",      "Armand",     "Armando",     "Arnaud",     "Arne",
    "Arnold",      "Aron",       "Arthur",     "Arturo",      "Arun",       "Arvind",
    "Aryan",       "Asha",       "Asher",      "Ashley",      "Ashok",      "Ashton",
    "Astrid",      "Athena",     "Aubrey",     "Audrey",      "Augusto",    "Aurelia",
    "Aurora",      "Austin",     "Ava",        "Avery",       "Axel",       "Aya",
    "Ayumi",       "Aziz",       "Barbara",    "Barry",       "Bart",       "Basil",
    "Bastian",     "Beatrice",   "Beatriz",    "Becky",       "Belinda",    "Bella",
    "Ben",         "Benedict",   "Benjamin",   "Bennett",     "Benny",      "Benoit",
    "Bernard",     "Bernardo",   "Bernd",      "Bernice",     "Bert",       "Bertha",
    "Bertrand",    "Beth",       "Bethany",    "Betsy",       "Betty",      "Beverly",
    "Bianca",      "Bilal",      "Billy",      "Birgit",      "Bjorn",      "Blaine",
    "Blair",       "Blake",      "Blanca",     "Bob",         "Bobby",      "Bogdan",
    "Bonnie",      "Boris",      "Brad",       "Braden",      "Bradley",    "Brady",
    "Bram",        "Brandon",    "Brandy",     "Brayden",     "Brenda",     "Brendan",
    "Brent",       "Brett",      "Brian",      "Briana",      "Brianna",    "Bridget",
    "Brigitte",    "Britney",    "Brittany",   "Brock",       "Brody",      "Brooke",
    "Bruce",       "Bruno",      "Bryan",      "Bryce",       "Byron",      "Caleb",
    "Callie",      "Callum",     "Calvin",     "Camden",      "Cameron",    "Camila",
    "Camilla",     "Camille",    "Candace",    "Candice",     "Cara",       "Carina",
    "Carl",        "Carla",      "Carlo",      "Carlos",      "Carly",      "Carmen",
    "Carol",       "Carole",     "Carolina",   "Caroline",    "Carolyn",    "Carrie",
    "Carson",      "Carter",     "Cary",       "Casey",       "Casper",     "Cassandra",
    "Cassidy",     "Catalina",   "Catherine",  "Cathy",       "Cecil",      "Cecile",
    "Cecilia",     "Cedric",     "Celeste",    "Celia",       "Celine",     "Cesar",
    "Chad",        "Chandra",    "Chantal",    "Charlene",    "Charles",    "Charlie",
    "Charlotte",   "Chelsea",    "Chen",       "Cheryl",      "Chester",    "Chiara",
    "Chloe",       "Chris",      "Christa",    "Christian",   "Christiane", "Christina",
    "Christine",   "Christoph",  "Christophe", "Christopher", "Christy",    "Chuck",
    "Cindy",       "Claire",     "Clara",      "Clarence",    "Clarissa",   "Clark",
    "Claude",      "Claudia",    "Claudio",    "Clayton",     "Clement",    "Clifford",
    "Clint",       "Clinton",    "Clive",      "Clyde",       "Cody",       "Colette",
    "Colin",       "Colleen",    "Collin",     "Colton",      "Connie",     "Connor",
    "Conor",       "Conrad",     "Constance",  "Cora",        "Corbin",     "Corey",
    "Corinne",     "Cornelia",   "Cornelius",  "Cory",        "Courtney",   "Craig",
    "Cristian",    "Cristina",   "Curtis",     "Cynthia",     "Cyril",      "Cyrus",
    "Dagmar",      "Dale",       "Dalton",     "Damian",      "Damien",     "Damon",
    "Dan",         "Dana",       "Dane",       "Danica",      "Daniel",     "Daniela",
    "Daniele",     "Daniella",   "Danielle",   "Danny",       "Dante",      "Daphne",
    "Dara",        "Darcy",      "Daria",      "Dario",       "Darius",     "Darlene",
    "Darnell",     "Darrell",    "Darren",     "Darryl",      "Daryl",      "Dave",
    "David",       "Davide",     "Dawson",     "Deanna",      "Debbie",     "Deborah",
    "Debra",       "Declan",     "Deepak",     "Deirdre",     "Delaney",    "Delia",
    "Delilah",     "Demetrius",  "Denis",      "Denise",      "Dennis",     "Derek",
    "Derrick",     "Desiree",    "Desmond",    "Devin",       "Devon",      "Dexter",
    "Diana",       "Diane",      "Dianna",     "Dianne",      "Diego",      "Dieter",
    "Dietrich",    "Dillon",     "Dimitri",    "Dina",        "Dinesh",     "Dino",
    "Dirk",        "Divya",      "Dmitri",     "Dmitry",      "Dolores",    "Domenico",
    "Domingo",     "Dominic",    "Dominick",   "Dominik",     "Dominique",  "Donald",
    "Donna",       "Donnie",     "Donovan",    "Dora",        "Doreen",     "Dorian",
    "Doris",       "Dorothy",    "Doug",       "Douglas",     "Drake",      "Duane",
    "Duncan",      "Dustin",     "Dwayne",     "Dwight",      "Dylan",      "Ebony",
    "Eddie",       "Eddy",       "Edgar",      "Edith",       "Edmond",     "Edmund",
    "Edna",        "Edsger",     "Eduardo",    "Edward",      "Edwin",      "Eileen",
    "Elaine",      "Eleanor",    "Elena",      "Eli",         "Eliana",     "Elias",
    "Elijah",      "Elina",      "Elisa",      "Elisabeth",   "Elise",      "Eliza",
    "Elizabeth",   "Ella",       "Ellen",      "Ellie",       "Elliot",     "Elliott",
    "Ellis",       "Elmer",      "Elodie",     "Eloise",      "Elsa",       "Elsie",
    "Elton",       "Elvira",     "Elvis",      "Emanuel",     "Emerson",    "Emery",
    "Emil",        "Emile",      "Emilia",     "Emiliano",    "Emilie",     "Emilio",
    "Emily",       "Emma",       "Emmanuel",   "Emmett",      "Enid",       "Enrico",
    "Enrique",     "Enzo",       "Eric",       "Erica",       "Erich",      "Erick",
    "Erik",        "Erika",      "Erin",       "Ernest",      "Ernesto",    "Ernie",
    "Ernst",       "Errol",      "Erwin",      "Esmeralda",   "Esperanza",  "Esteban",
    "Estelle",     "Esther",     "Ethan",      "Ethel",       "Etienne",    "Eugene",
    "Eugenia",     "Eunice",     "Eva",        "Evan",        "Evangeline", "Eve",
    "Evelyn",      "Everett",    "Evie",       "Ewan",        "Ezekiel",    "Ezra",
    "Fabian",      "Fabien",     "Fabio",      "Faisal",      "Fanny",      "Farah",
    "Farid",       "Farida",     "Fatima",     "Faye",        "Federico",   "Fei",
    "Felicia",     "Felicity",   "Felipe",     "Felix",       "Ferdinand",  "Fernando",
    "Fidel",       "Filip",      "Filippo",    "Finley",      "Finn",       "Fiona",
    "Fletcher",    "Florence",   "Florian",    "Floyd",       "Flynn",      "Forrest",
    "Fran",        "Frances",    "Francesca",  "Francesco",   "Francine",   "Francis",
    "Francisco",   "Franco",     "Francois",   "Francoise",   "Frank",      "Frankie",
    "Franklin",    "Frans",      "Franz",      "Fred",        "Freddie",    "Frederic",
    "Frederick",   "Frederik",   "Fredrik",    "Freya",       "Frida",      "Friedrich",
    "Fritz",       "Gabe",       "Gabriel",    "Gabriela",    "Gabriele",   "Gabriella",
    "Gabrielle",   "Gael",       "Gail",       "Galen",       "Gareth",     "Garrett",
    "Garry",       "Garth",      "Gary",       "Gavin",       "Gayle",      "Gemma",
    "Genevieve",   "Geoff",      "Geoffrey",   "Georg",       "George",     "Georges",
    "Georgia",     "Georgina",   "Gerald",     "Geraldine",   "Gerard",     "Gerardo",
    "Gerd",        "Gerhard",    "Gerry",      "Gertrude",    "Giacomo",    "Giada",
    "Gian",        "Giancarlo",  "Gianluca",   "Gianna",      "Gianni",     "Gideon",
    "Gigi",        "Gilbert",    "Gilberto",   "Giles",       "Gilles",     "Gillian",
    "Gina",        "Ginny",      "Gino",       "Giorgio",     "Giovanna",   "Giovanni",
    "Giselle",     "Giulia",     "Giuliano",   "Giulio",      "Giuseppe",   "Gladys",
    "Glen",        "Glenda",     "Glenn",      "Gloria",      "Godfrey",    "Gonzalo",
    "Goran",       "Gordon",     "Grace",      "Gracie",      "Graciela",   "Grady",
    "Graham",      "Grayson",    "Greg",       "Gregg",       "Gregor",     "Gregorio",
    "Gregory",     "Greta",      "Gretchen",   "Griffin",     "Grover",     "Guadalupe",
    "Guido",       "Guillaume",  "Guillermo",  "Gunnar",      "Gunter",     "Gunther",
    "Gus",         "Gustavo",    "Gwen",       "Gwendolyn",   "Habib",      "Hadi",
    "Hadley",      "Hailey",     "Hakan",      "Hal",         "Haley",      "Hallie",
    "Hamid",       "Hamilton",   "Hamish",     "Hamza",       "Hana",       "Hanna",
    "Hannah",      "Hannes",     "Hans",       "Hao",         "Harald",     "Harlan",
    "Harley",      "Harold",     "Harper",     "Harriet",     "Harrison",   "Harry",
    "Haruki",      "Haruto",     "Harvey",     "Hasan",       "Hassan",     "Hattie",
    "Hayden",      "Hayley",     "Heath",      "Heather",     "Hector",     "Hedwig",
    "Heidi",       "Heike",      "Heiko",      "Heinrich",    "Heinz",      "Helen",
    "Helena",      "Helene",     "Helga",      "Helmut",      "Hendrik",    "Henri",
    "Henrietta",   "Henrik",     "Henrique",   "Henry",       "Herbert",    "Herman",
    "Hermann",     "Hermione",   "Hernan",     "Hilary",      "Hilda",      "Hillary",
    "Hina",        "Hiro",       "Hiroko",     "Hiroshi",     "Holger",     "Homer",
    "Horace",      "Horacio",    "Horst",      "Howard",      "Hubert",     "Hudson",
    "Hugh",        "Hugo",       "Humberto",   "Humphrey",    "Hussein",    "Ian",
    "Ibrahim",     "Ida",        "Idris",      "Ignacio",     "Igor",       "Iker",
    "Ilana",       "Ilona",      "Ilya",       "Imani",       "Imogen",     "Imran",
    "Ina",         "Ines",       "Inez",       "Inga",        "Inge",       "Ingo",
    "Ingrid",      "Ira",        "Irena",      "Irene",       "Irina",      "Irma",
    "Irvin",       "Irving",     "Irwin",      "Isaac",       "Isabel",     "Isabela",
    "Isabella",    "Isabelle",   "Isaiah",     "Isidro",      "Isla",       "Ismael",
    "Ismail",      "Israel",     "Ivan",       "Ivana",       "Ivette",     "Ivo",
    "Ivonne",      "Izumi",      "Jacek",      "Jacinta",     "Jack",       "Jackie",
    "Jackson",     "Jacob",      "Jacqueline", "Jacques",     "Jada",       "Jaden",
    "Jae",         "Jaime",      "Jairo",      "Jake",        "Jakob",      "Jakub",
    "Jamal",       "James",      "Jameson",    "Jamie",       "Jamil",      "Jamila",
    "Jana",        "Jane",       "Janelle",    "Janet",       "Janette",    "Janice",
    "Janie",       "Janine",     "Janis",      "Janna",       "Jannik",     "Jared",
    "Jarod",       "Jarred",     "Jarrett",    "Jarrod",      "Jarvis",     "Jasmin",
    "Jasmine",     "Jason",      "Javier",     "Jay",         "Jaya",       "Jayce",
    "Jayden",      "Jaylen",     "Jayson",     "Jazmin",      "Jean",       "Jeanette",
    "Jeanie",      "Jeanine",    "Jeanne",     "Jeannette",   "Jeannie",    "Jed",
    "Jeff",        "Jeffery",    "Jeffrey",    "Jelena",      "Jena",       "Jenna",
    "Jennie",      "Jennifer",   "Jenny",      "Jens",        "Jensen",     "Jerald",
    "Jeremiah",    "Jeremy",     "Jermaine",   "Jerome",      "Jerry",      "Jesper",
    "Jess",        "Jesse",      "Jessica",    "Jessie",      "Jesus",      "Jian",
    "Jie",         "Jill",       "Jillian",    "Jim",         "Jimena",     "Jimmie",
    "Jimmy",       "Jin",        "Jing",       "Joachim",     "Joan",       "Joana",
    "Joann",       "Joanna",     "Joanne",     "Joaquin",     "Jocelyn",    "Jodi",
    "Jodie",       "Jody",       "Joe",        "Joel",        "Joelle",     "Joey",
    "Johan",       "Johann",     "Johanna",    "Johannes",    "John",       "Johnathan",
    "Johnnie",     "Johnny",     "Jolene",     "Jon",         "Jonah",      "Jonas",
    "Jonathan",    "Jonathon",   "Joni",       "Joon",        "Jordan",     "Jordi",
    "Jorg",        "Jorge",      "Jorgen",     "Joris",       "Jorn",       "Jose",
    "Josef",       "Josefina",   "Joseph",     "Josephine",   "Josh",       "Joshua",
    "Josiah",      "Josie",      "Josue",      "Joyce",       "Juan",       "Juana",
    "Juanita",     "Jude",       "Judith",     "Judy",        "Jules",      "Julia",
    "Julian",      "Juliana",    "Juliane",    "Julianna",    "Julianne",   "Julie",
    "Julien",      "Juliet",     "Juliette",   "Julio",       "Julius",     "Jun",
    "Junaid",      "Junior",     "Junko",      "Jurgen",      "Justin",     "Justina",
    "Justine",     "Kade",       "Kaden",      "Kai",         "Kaia",       "Kaitlin",
    "Kaitlyn",     "Kaleb",      "Kali",       "Kalvin",      "Kamal",      "Kamala",
    "Kamil",       "Kamila",     "Kane",       "Kaori",       "Karan",      "Kareem",
    "Karen",       "Kari",       "Karim",      "Karima",      "Karin",      "Karina",
    "Karine",      "Karl",       "Karla",      "Karolina",    "Karsten",    "Karyn",
    "Kasey",       "Kassandra",  "Katarina",   "Katarzyna",   "Kate",       "Katelyn",
    "Katerina",    "Katharina",  "Katharine",  "Katherine",   "Kathleen",   "Kathrin",
    "Kathryn",     "Kathy",      "Katia",      "Katie",       "Katja",      "Katrin",
    "Katrina",     "Katy",       "Katya",      "Kavita",      "Kay",        "Kaya",
    "Kayla",       "Kaylee",     "Kayleigh",   "Kazuki",      "Keanu",      "Keaton",
    "Keiko",       "Keira",      "Keisha",     "Keith",       "Kellan",     "Kellen",
    "Kelley",      "Kelli",      "Kellie",     "Kelly",       "Kelsey",     "Kelvin",
    "Ken",         "Kendall",    "Kendra",     "Kendrick",    "Kenji",      "Kennedy",
    "Kenneth",     "Kenny",      "Kent",       "Kenton",      "Keri",       "Kermit",
    "Kerri",       "Kerry",      "Kerstin",    "Keshav",      "Kevin",      "Khaled",
    "Khalid",      "Khalil",     "Kian",       "Kiana",       "Kiara",      "Kieran",
    "Kiersten",    "Kiley",      "Kim",        "Kimberley",   "Kimberly",   "Kira",
    "Kiran",       "Kirby",      "Kirk",       "Kirsten",     "Kirstin",    "Kirsty",
    "Klara",       "Klaus",      "Kobe",       "Kody",        "Kohei",      "Koji",
    "Konrad",      "Konstantin", "Kora",       "Kory",        "Kourtney",   "Kris",
    "Krish",       "Krishna",    "Krista",     "Kristen",     "Krister",    "Kristi",
    "Kristian",    "Kristie",    "Kristin",    "Kristina",    "Kristine",   "Kristofer",
    "Kristoffer",  "Kristopher", "Kristy",     "Krystal",     "Kunal",      "Kurt",
    "Kurtis",      "Kyla",       "Kyle",       "Kylee",       "Kyler",      "Kylie",
    "Kyoko",       "Kyra",       "Lacey",      "Lachlan",     "Laila",      "Lamar",
    "Lamont",      "Lana",       "Lance",      "Landon",      "Laney",      "Lara",
    "Larissa",     "Larry",      "Lars",       "Lasse",       "Latasha",    "Latoya",
    "Laura",       "Laurel",     "Lauren",     "Laurence",    "Laurent",    "Laurie",
    "Laverne",     "Lawrence",   "Lawson",     "Layla",       "Lazaro",     "Lea",
    "Leah",        "Leander",    "Leandro",    "Leann",       "Leanna",     "Leanne",
    "Lee",         "Leif",       "Leigh",      "Leila",       "Leilani",    "Lela",
    "Leland",      "Lena",       "Lene",       "Lennart",     "Lennon",     "Lennox",
    "Lenny",       "Lenora",     "Lenore",     "Leo",         "Leon",       "Leona",
    "Leonard",     "Leonardo",   "Leonel",     "Leonid",      "Leonor",     "Leopold",
    "Leroy",       "Les",        "Lesley",     "Leslie",      "Lester",     "Leticia",
    "Lev",         "Levi",       "Lewis",      "Lexi",        "Leyla",      "Lia",
    "Liam",        "Liana",      "Libby",      "Lidia",       "Lila",       "Lilah",
    "Lilia",       "Lilian",     "Liliana",    "Lillie",      "Lilly",      "Lin",
    "Lina",        "Lincoln",    "Linda",      "Lindsay",     "Lindsey",    "Linnea",
    "Linus",       "Lionel",     "Lisa",       "Lise",        "Lisette",    "Livia",
    "Liz",         "Liza",       "Lizbeth",    "Lizeth",      "Lizette",    "Lizzie",
    "Lloyd",       "Logan",      "Lois",       "Lola",        "Lonnie",     "Lora",
    "Loraine",     "Lorelei",    "Loren",      "Lorena",      "Lorenzo",    "Loretta",
    "Lori",        "Lorie",      "Lorna",      "Lorne",       "Lorraine",   "Lothar",
    "Lottie",      "Lou",        "Louie",      "Louis",       "Louisa",     "Louise",
    "Lourdes",     "Lowell",     "Luana",      "Luca",        "Lucas",      "Lucia",
    "Lucian",      "Luciana",    "Luciano",    "Lucie",       "Lucien",     "Lucille",
    "Lucinda",     "Lucio",      "Lucius",     "Lucy",        "Ludmila",    "Ludwig",
    "Luigi",       "Luis",       "Luisa",      "Luise",       "Luka",       "Lukas",
    "Lukasz",      "Luke",       "Lula",       "Lulu",        "Luna",       "Lupe",
    "Luther",      "Lutz",       "Luz",        "Lydia",       "Lyla",       "Lyle",
    "Lynda",       "Lynette",    "Lynn",       "Lynne",       "Mabel",      "Macey",
    "Mack",        "Mackenzie",  "Macy",       "Maddox",      "Maddy",      "Madeleine",
    "Madeline",    "Madelyn",    "Madge",      "Madison",     "Madonna",    "Mae",
    "Maeve",       "Magali",     "Magda",      "Magdalena",   "Maggie",     "Magnus",
    "Maha",        "Mahdi",      "Mahesh",     "Mahmoud",     "Mai",        "Maia",
    "Maisie",      "Maja",       "Makayla",    "Makenna",     "Makenzie",   "Makoto",
    "Malachi",     "Malak",      "Malcolm",    "Malek",       "Malia",      "Malik",
    "Malika",      "Malin",      "Mallory",    "Malte",       "Mamie",      "Manami",
    "Mandy",       "Manfred",    "Manish",     "Manoj",       "Manon",      "Mansour",
    "Manuel",      "Manuela",    "Mara",       "Marc",        "Marcel",     "Marcela",
    "Marcella",    "Marcello",   "Marcelo",    "Marcia",      "Marcie",     "Marco",
    "Marcos",      "Marcus",     "Marcy",      "Maren",       "Margaret",   "Margarita",
    "Marge",       "Margery",    "Margie",     "Margo",       "Margot",     "Marguerite",
    "Mari",        "Maria",      "Mariah",     "Mariam",      "Marian",     "Mariana",
    "Marianna",    "Marianne",   "Mariano",    "Maribel",     "Maricela",   "Marie",
    "Mariel",      "Mariela",    "Marielle",   "Marika",      "Mariko",     "Marilyn",
    "Marina",      "Mario",      "Marion",     "Marisa",      "Marisol",    "Marissa",
    "Maritza",     "Marjorie",   "Marko",      "Markus",      "Marla",      "Marlene",
    "Marley",      "Marlin",     "Marlon",     "Marni",       "Marnie",     "Marquis",
    "Marsha",      "Marshall",   "Marta",      "Martha",      "Martin",     "Martina",
    "Martine",     "Martino",    "Marty",      "Martyn",      "Marvin",     "Mary",
    "Maryam",      "Maryann",    "Masaki",     "Masako",      "Masaru",     "Masashi",
    "Mason",       "Massimo",    "Matej",      "Mateo",       "Mateusz",    "Mathew",
    "Mathias",     "Mathieu",    "Mathilda",   "Mathilde",    "Matias",     "Matilda",
    "Matt",        "Matteo",     "Matthew",    "Matthias",    "Matthieu",   "Matti",
    "Mattie",      "Maud",       "Maude",      "Maura",       "Maureen",    "Maurice",
    "Mauricio",    "Maurizio",   "Mauro",      "Mavis",       "Maxime",     "Maximilian",
    "Maximiliano", "Maximilien", "Maximo",     "Maximus",     "Maxine",     "Maxwell",
    "Maya",        "Mayra",      "Mayumi",     "Mckenna",     "Mckenzie",   "Meagan",
    "Meaghan",     "Meera",      "Meg",        "Megan",       "Meghan",     "Mehdi",
    "Mehmet",      "Mei",        "Meike",      "Mel",         "Melania",    "Melanie",
    "Melba",       "Melina",     "Melinda",    "Melisa",      "Melissa",    "Melvin",
    "Meredith",    "Merle",      "Merlin",     "Merrill",     "Meryl",      "Mia",
    "Micah",       "Michael",    "Michaela",   "Michal",      "Micheal",    "Michel",
    "Michele",     "Michelle",   "Michiko",    "Mick",        "Mickey",     "Miguel",
    "Mihaela",     "Mihai",      "Mihir",      "Miho",        "Mika",       "Mikael",
    "Mikaela",     "Mikayla",    "Mike",       "Mikel",       "Mikhail",    "Miki",
    "Mikio",       "Mikkel",     "Mikko",      "Mila",        "Milagros",   "Milan",
    "Milana",      "Mildred",    "Milena",     "Miley",       "Millard",    "Millicent",
    "Millie",      "Milo",       "Milos",      "Milton",      "Mimi",       "Mina",
    "Minako",      "Mindy",      "Minerva",    "Ming",        "Minh",       "Minnie",
    "Mira",        "Miranda",    "Mireia",     "Mireille",    "Mirela",     "Mireya",
    "Miriam",      "Mirjam",     "Mirko",      "Miroslav",    "Misha",      "Mitch",
    "Mitchell",    "Mitsuko",    "Miya",       "Miyuki",      "Mohamed",    "Mohammad",
    "Mohammed",    "Mohan",      "Mohit",      "Moira",       "Moises",     "Mollie",
    "Molly",       "Mona",       "Monica",     "Monika",      "Monique",    "Monroe",
    "Monte",       "Montgomery", "Monty",      "Morgan",      "Moriah",     "Moritz",
    "Morris",      "Mortimer",   "Morton",     "Moses",       "Moshe",      "Mounir",
    "Muhammad",    "Muhammed",   "Mukesh",     "Muna",        "Munir",      "Murad",
    "Murat",       "Muriel",     "Murphy",     "Murray",      "Musa",       "Mustafa",
    "Mya",         "Myles",      "Myra",       "Myriam",      "Myrna",      "Myron",
    "Myrtle",      "Nabil",      "Nabila",     "Nada",        "Nadeem",     "Nader",
    "Nadia",       "Nadine",     "Nadir",      "Nadja",       "Naiara",     "Naila",
    "Naima",       "Nala",       "Nan",        "Nana",        "Nanako",     "Nancy",
    "Nandini",     "Nanette",    "Naoko",      "Naomi",       "Napoleon",   "Nara",
    "Narendra",    "Naresh",     "Narges",     "Nasir",       "Nasser",     "Nat",
    "Natalia",     "Natalie",    "Natalya",    "Natascha",    "Natasha",    "Nate",
    "Nathalie",    "Nathan",     "Nathanael",  "Nathaniel",   "Natsuki",    "Natsumi",
    "Naveen",      "Navid",      "Nawal",      "Nayla",       "Nazia",      "Neal",
    "Ned",         "Neel",       "Neelam",     "Neeraj",      "Neha",       "Nehemiah",
    "Neil",        "Nell",       "Nellie",     "Nelly",       "Nelson",     "Nerea",
    "Nestor",      "Neva",       "Neville",    "Newton",      "Ngoc",       "Nia",
    "Niall",       "Niamh",      "Nicholas",   "Nichole",     "Nicki",      "Nickolas",
    "Nicky",       "Nico",       "Nicola",     "Nicolas",     "Nicole",     "Nicolette",
    "Nida",        "Niels",      "Nigel",      "Nikhil",      "Niki",       "Nikita",
    "Nikki",       "Niklas",     "Niklaus",    "Niko",        "Nikola",     "Nikolai",
    "Nikolas",     "Nikolaus",   "Nikos",      "Nila",        "Niles",      "Nils",
    "Nima",        "Nina",       "Ning",       "Nino",        "Nisha",      "Nishant",
    "Nita",        "Nitin",      "Noah",       "Noam",        "Noe",        "Noel",
    "Noelia",      "Noelle",     "Noemi",      "Nola",        "Nolan",      "Nona",
    "Noor",        "Nora",       "Norah",      "Norbert",     "Norberto",   "Noreen",
    "Noriko",      "Norma",      "Norman",     "Norris",      "Nour",       "Noura",
    "Nuria",       "Nyla",       "Oakley",     "Octavia",     "Octavio",    "Odelia",
    "Odell",       "Odessa",     "Odette",     "Odile",       "Ofelia",     "Oisin",
    "Oksana",      "Ola",        "Olaf",       "Olav",        "Ole",        "Oleg",
    "Olena",       "Olesya",     "Olga",       "Oliver",      "Olivia",     "Olivier",
    "Ollie",       "Olof",       "Omar",       "Omer",        "Omid",       "Ona",
    "Ondrej",      "Onur",       "Oona",       "Ophelia",     "Oran",       "Orla",
    "Orlando",     "Orson",      "Orville",    "Osamu",       "Oscar",      "Oskar",
    "Osman",       "Osvaldo",    "Oswaldo",    "Otis",        "Otto",       "Owen",
    "Ozzy",        "Pablo",      "Paco",       "Paddy",       "Padma",      "Padraig",
    "Paige",       "Paisley",    "Palmer",     "Paloma",      "Pam",        "Pamela",
    "Pandora",     "Pankaj",     "Paola",      "Paolo",       "Parisa",     "Parker",
    "Parth",       "Parvati",    "Pascal",     "Pascale",     "Pasquale",   "Patrice",
    "Patricia",    "Patricio",   "Patrick",    "Patrik",      "Patsy",      "Patti",
    "Patty",       "Paul",       "Paula",      "Paulette",    "Paulina",    "Pauline",
    "Paulo",       "Pavel",      "Pawan",      "Pawel",       "Paxton",     "Payal",
    "Payton",      "Peder",      "Pedro",      "Peggy",       "Pei",        "Pelle",
    "Penelope",    "Pepe",       "Percival",   "Percy",       "Perla",      "Pernilla",
    "Perry",       "Petar",      "Pete",       "Peter",       "Petra",      "Petros",
    "Peyton",      "Phil",       "Philip",     "Philippe",    "Phillip",    "Philomena",
    "Phoebe",      "Phuong",     "Phyllis",    "Pia",         "Piero",      "Pierre",
    "Pietro",      "Pilar",      "Piotr",      "Pippa",       "Polina",     "Polly",
    "Pooja",       "Porter",     "Portia",     "Pradeep",     "Prakash",    "Pranav",
    "Prasad",      "Prashant",   "Praveen",    "Preeti",      "Prem",       "Prescott",
    "Presley",     "Preston",    "Priscilla",  "Priya",       "Priyanka",   "Prudence",
    "Puja",        "Qadir",      "Qasim",      "Qian",        "Qiang",      "Qing",
    "Quang",       "Quentin",    "Quincy",     "Quinlan",     "Quinn",      "Quintin",
    "Quinton",     "Quyen",      "Rabia",      "Rachael",     "Rachel",     "Rachelle",
    "Radek",       "Radha",      "Radhika",    "Radu",        "Rae",        "Rafael",
    "Rafaela",     "Raffaele",   "Rafi",       "Rafiq",       "Ragnar",     "Ragnhild",
    "Raheem",      "Rahim",      "Rahman",     "Rahul",       "Raina",      "Rainer",
    "Raisa",       "Raj",        "Raja",       "Rajesh",      "Rajiv",      "Raju",
    "Rakesh",      "Raleigh",    "Ralf",       "Ralph",       "Rama",       "Raman",
    "Ramesh",      "Rami",       "Ramiro",     "Ramon",       "Ramona",     "Ramses",
    "Rana",        "Randal",     "Randall",    "Randi",       "Randolph",   "Randy",
    "Rania",       "Ranjit",     "Raphael",    "Raquel",      "Rasha",      "Rashad",
    "Rasheed",     "Rashid",     "Rashida",    "Rashmi",      "Rasmus",     "Raul",
    "Raveena",     "Ravi",       "Ravinder",   "Raya",        "Rayan",      "Raymond",
    "Raymundo",    "Rayna",      "Razia",      "Reagan",      "Reba",       "Rebecca",
    "Rebekah",     "Reece",      "Reem",       "Reena",       "Reese",      "Regan",
    "Reggie",      "Regina",     "Reginald",   "Regine",      "Rehan",      "Reid",
    "Reiko",       "Reina",      "Reinaldo",   "Reiner",      "Reinhard",   "Reinhold",
    "Rekha",       "Remi",       "Remington",  "Remo",        "Remy",       "Rena",
    "Renaldo",     "Renata",     "Renate",     "Renato",      "Rene",       "Renee",
    "Renzo",       "Reshma",     "Reuben",     "Rey",         "Reyes",      "Reyna",
    "Reynaldo",    "Rhea",       "Rhett",      "Rhian",       "Rhianna",    "Rhiannon",
    "Rhoda",       "Rhona",      "Rhonda",     "Ria",         "Rian",       "Riana",
    "Rianna",      "Ricardo",    "Riccardo",   "Richie",      "Rick",       "Rickey",
    "Ricki",       "Ricky",      "Rico",       "Ridley",      "Rigoberto",  "Rihanna",
    "Rika",        "Riki",       "Riku",       "Riley",       "Rima",       "Rina",
    "Ringo",       "Rino",       "Risa",       "Rishabh",     "Rishi",      "Rita",
    "Ritu",        "Riya",       "Riyad",      "Rizwan",      "Roan",       "Robbie",
    "Robby",       "Robert",     "Roberta",    "Roberto",     "Robyn",      "Rocco",
    "Rochelle",    "Rocio",      "Roderic",    "Roderick",    "Rodger",     "Rodney",
    "Rodolfo",     "Rodrigo",    "Rogelio",    "Roger",       "Rohan",      "Rohit",
    "Roland",      "Rolando",    "Rolf",       "Roma",        "Romain",     "Romana",
    "Romano",      "Romeo",      "Romero",     "Romina",      "Romulus",    "Ron",
    "Rona",        "Ronald",     "Ronan",      "Ronda",       "Roni",       "Ronnie",
    "Ronny",       "Roosevelt",  "Rory",       "Rosa",        "Rosalba",    "Rosalia",
    "Rosalie",     "Rosalina",   "Rosalind",   "Rosalinda",   "Rosalyn",    "Rosana",
    "Rosanna",     "Rosanne",    "Rosario",    "Roscoe",      "Rosella",    "Roselyn",
    "Rosemarie",   "Rosemary",   "Rosendo",    "Rosetta",     "Roshni",     "Rosie",
    "Rosina",      "Rosita",     "Roslyn",     "Ross",        "Rossana",    "Rosy",
    "Rowan",       "Rowena",     "Roxana",     "Roxane",      "Roxanne",    "Roxie",
    "Roxy",        "Roy",        "Royce",      "Ruben",       "Rubi",       "Rubin",
    "Ruchika",     "Rudi",       "Rudolf",     "Rudolfo",     "Rudolph",    "Rudy",
    "Rueben",      "Rufus",      "Rui",        "Rupert",      "Rupesh",     "Ruslan",
    "Russ",        "Russel",     "Russell",    "Ruth",        "Ruthie",     "Ruud",
    "Ryan",        "Ryann",      "Ryder",      "Ryker",       "Rylan",      "Ryland",
    "Rylee",       "Ryleigh",    "Ryley",      "Ryo",         "Ryohei",     "Ryota",
    "Ryu",         "Ryuji",      "Saad",       "Saba",        "Sabina",     "Sabine",
    "Sabra",       "Sabrina",    "Sacha",      "Sachiko",     "Sachin",     "Sada",
    "Sade",        "Sadia",      "Sadie",      "Saeed",       "Safa",       "Safia",
    "Safiya",      "Sagar",      "Sahar",      "Sahara",      "Sahil",      "Sai",
    "Said",        "Saida",      "Saif",       "Saima",       "Saira",      "Sajid",
    "Sajjad",      "Saki",       "Sakura",     "Sal",         "Salah",      "Salim",
    "Salima",      "Salina",     "Sally",      "Salma",       "Salman",     "Salome",
    "Salvador",    "Salvatore",  "Sam",        "Saman",       "Samantha",   "Samara",
    "Sameer",      "Sameera",    "Sami",       "Samia",       "Samir",      "Samira",
    "Sammie",      "Sammy",      "Samson",     "Samuel",      "Sana",       "Sanaa",
    "Sanam",       "Sandeep",    "Sander",     "Sandi",       "Sandra",     "Sandro",
    "Sanford",     "Sang",       "Sangeeta",   "Sania",       "Sanja",      "Sanjay",
    "Sanjeev",     "Sanjiv",     "Sanna",      "Santana",     "Santiago",   "Santino",
    "Santo",       "Santos",     "Santosh",    "Sanya",       "Sapna",      "Sara",
    "Sarah",       "Sarai",      "Sarina",     "Sarita",      "Sasha",      "Saskia",
    "Satish",      "Satomi",     "Satoshi",    "Satyam",      "Saul",       "Saurabh",
    "Savino",      "Savio",      "Sawyer",     "Sayed",       "Sayuri",     "Scarlett",
    "Schuyler",    "Scot",       "Scott",      "Scottie",     "Scotty",     "Seamus",
    "Sean",        "Seb",        "Sebastian",  "Sebastiano",  "Sebastien",  "Seema",
    "Selah",       "Selena",     "Selene",     "Selim",       "Selina",     "Selma",
    "Selwyn",      "Sema",       "Sena",       "Serafina",    "Serena",     "Serge",
    "Sergei",      "Sergey",     "Sergio",     "Serina",      "Seth",       "Setsuko",
    "Seung",       "Severin",    "Severino",   "Severo",      "Seymour",    "Shadi",
    "Shae",        "Shafiq",     "Shah",       "Shahid",      "Shahnaz",    "Shai",
    "Shaila",      "Shaina",     "Shaka",      "Shakeel",     "Shakir",     "Shakira",
    "Shakti",      "Shalini",    "Shalom",     "Shamik",      "Shamil",     "Shana",
    "Shane",       "Shanel",     "Shanelle",   "Shani",       "Shania",     "Shanice",
    "Shankar",     "Shanna",     "Shannon",    "Shanta",      "Shantel",    "Shanti",
    "Shaquille",   "Shara",      "Sharan",     "Shari",       "Sharif",     "Sharifa",
    "Sharla",      "Sharlene",   "Sharmila",   "Sharon",      "Shaun",      "Shauna",
    "Shawn",       "Shawna",     "Shay",       "Shayla",      "Shayna",     "Shayne",
    "Shea",        "Sheba",      "Sheena",     "Sheila",      "Shelby",     "Sheldon",
    "Shelley",     "Shelly",     "Shelton",    "Shepard",     "Shepherd",   "Sheree",
    "Sheri",       "Sheridan",   "Sherri",     "Sherrie",     "Sherry",     "Sherwood",
    "Sheryl",      "Shigeru",    "Shiloh",     "Shilpa",      "Shin",       "Shinichi",
    "Shinji",      "Shino",      "Shira",      "Shireen",     "Shirin",     "Shirley",
    "Shiv",        "Shiva",      "Shivam",     "Shivani",     "Shizuka",    "Shizuko",
    "Shlomo",      "Sho",        "Shoaib",     "Shobha",      "Shohei",     "Shoji",
    "Shona",       "Shoshana",   "Shreya",     "Shruti",      "Shu",        "Shubham",
    "Shulamit",    "Shun",       "Shweta",     "Shyla",       "Sian",       "Siara",
    "Sibyl",       "Sid",        "Siddharth",  "Siddhartha",  "Sidney",     "Sigmund",
    "Signe",       "Sigrid",     "Sigurd",     "Siham",       "Silas",      "Silke",
    "Silvana",     "Silvia",     "Silvio",     "Sima",        "Simona",     "Simone",
    "Simran",      "Sina",       "Sinclair",   "Sindy",       "Sinead",     "Siobhan",
    "Siri",        "Sita",       "Siv",        "Siva",        "Sixto",      "Skyla",
    "Skylar",      "Skyler",     "Slade",      "Slava",       "Sloan",      "Sloane",
    "Smita",       "Sneha",      "Sofia",      "Sofie",       "Sohail",     "Sohan",
    "Sohrab",      "Solange",    "Soledad",    "Solomon",     "Sommer",     "Sona",
    "Sonal",       "Sonali",     "Sondra",     "Sonia",       "Sonja",      "Sonny",
    "Sonya",       "Sora",       "Soraya",     "Soren",       "Spencer",    "Spenser",
    "Spiro",       "Srinivas",   "Stacey",     "Staci",       "Stacie",     "Stacy",
    "Stan",        "Stanislas",  "Stanislav",  "Stanislaw",   "Stanley",    "Stanton",
    "Starla",      "Stasia",     "Stefan",     "Stefani",     "Stefania",   "Stefanie",
    "Stefano",     "Steffen",    "Steffi",     "Stella",      "Stepan",     "Stephan",
    "Stephane",    "Stephania",  "Stephanie",  "Stephen",     "Stephon",    "Stevan",
    "Steve",       "Steven",     "Stevie",     "Stewart",     "Stig",       "Stina",
    "Stuart",      "Subhash",    "Sudha",      "Sudhir",      "Sue",        "Suellen",
    "Sufyan",      "Suhail",     "Sujata",     "Sujit",       "Suki",       "Sulaiman",
    "Suleiman",    "Sullivan",   "Sultan",     "Sultana",     "Suman",      "Sumi",
    "Sumiko",      "Sumit",      "Sumitra",    "Sunanda",     "Sundar",     "Sunder",
    "Sung",        "Sunil",      "Sunita",     "Supriya",     "Suraj",      "Suresh",
    "Suri",        "Surya",      "Susan",      "Susana",      "Susanna",    "Susannah",
    "Susanne",     "Susie",      "Susumu",     "Susy",        "Sutton",     "Suzan",
    "Suzanna",     "Suzanne",    "Suzette",    "Suzi",        "Suzie",      "Suzy",
    "Sven",        "Svenja",     "Svetlana",   "Swati",       "Sybil",      "Sybille",
    "Sydney",      "Syed",       "Sylvan",     "Sylvester",   "Sylvia",     "Sylvie",
    "Sylvio",      "Symone",     "Szymon",     "Tabatha",     "Tabitha",    "Tad",
    "Tadao",       "Tadashi",    "Tadeusz",    "Tae",         "Taha",       "Tahir",
    "Tahira",      "Tai",        "Taina",      "Takahiro",    "Takako",     "Takashi",
    "Takehiko",    "Takeo",      "Takeshi",    "Takumi",      "Takuya",     "Tal",
    "Tala",        "Talal",      "Talia",      "Talitha",     "Tallulah",   "Tamar",
    "Tamara",      "Tameka",     "Tami",       "Tamika",      "Tamiko",     "Tammi",
    "Tammie",      "Tammy",      "Tamra",      "Tana",        "Tandra",     "Tandy",
    "Tania",       "Tanika",     "Tanisha",    "Tanja",       "Tanner",     "Tanveer",
    "Tanya",       "Tao",        "Tara",       "Tarek",       "Tari",       "Tarik",
    "Tariq",       "Taro",       "Tarun",      "Taryn",       "Tasha",      "Tasia",
    "Tasneem",     "Tate",       "Tatiana",    "Tatsuo",      "Tatsuya",    "Tatum",
    "Tatyana",     "Tawana",     "Tawny",      "Taya",        "Tayla",      "Taylor",
    "Teagan",      "Teena",      "Tegan",      "Tejas",       "Tejinder",   "Telma",
    "Teo",         "Teodor",     "Teodora",    "Teodoro",     "Tera",       "Terence",
    "Teresa",      "Terese",     "Teresita",   "Teri",        "Terrance",   "Terrell",
    "Terrence",    "Terri",      "Terrie",     "Terry",       "Tessa",      "Tessie",
    "Tetsuya",     "Tevin",      "Thad",       "Thaddeus",    "Thalia",     "Thanh",
    "Thao",        "Thea",       "Thelma",     "Theo",        "Theodor",    "Theodora",
    "Theodore",    "Theodosia",  "Theresa",    "Therese",     "Theron",     "Thiago",
    "Thierry",     "Thinh",      "Thom",       "Thomas",      "Thomasina",  "Thor",
    "Thora",       "Thorsten",   "Thu",        "Thuy",        "Tia",        "Tiana",
    "Tiara",       "Tibor",      "Tierra",     "Tiffany",     "Tijana",     "Tilda",
    "Tillie",      "Tilman",     "Tim",        "Timmie",      "Timmy",      "Timo",
    "Timoteo",     "Timothee",   "Timothy",    "Tina",        "Tino",       "Tiphanie",
    "Tish",        "Tisha",      "Tito",       "Titus",       "Tiziana",    "Tiziano",
    "Tobi",        "Tobias",     "Tobin",      "Toby",        "Tod",        "Todd",
    "Tom",         "Tomas",      "Tomasz",     "Tomi",        "Tomiko",     "Tommie",
    "Tommy",       "Tomo",       "Tomoaki",    "Tomohiro",    "Tomoko",     "Tomomi",
    "Tomoyuki",    "Toni",       "Tonia",      "Tonja",       "Tony",       "Tonya",
    "Tora",        "Torben",     "Tori",       "Torsten",     "Tory",       "Tosha",
    "Toshiko",     "Toshio",     "Tova",       "Tovah",       "Tracey",     "Traci",
    "Tracie",      "Tracy",      "Tran",       "Trang",       "Travis",     "Treena",
    "Trena",       "Trent",      "Trenton",    "Tressa",      "Trevor",     "Trey",
    "Tricia",      "Trina",      "Trinh",      "Trinidad",    "Trish",      "Trisha",
    "Trista",      "Tristan",    "Tristen",    "Tristin",     "Troy",       "Trudi",
    "Trudy",       "Truman",     "Tuan",       "Tucker",      "Tula",       "Tunde",
    "Tushar",      "Tuyen",      "Tuyet",      "Twila",       "Twyla",      "Tyler",
    "Tyra",        "Tyree",      "Tyrell",     "Tyrese",      "Tyron",      "Tyrone",
    "Tyson",       "Ubaid",      "Ubaldo",     "Uday",        "Udo",        "Ugo",
    "Ula",         "Ulf",        "Uli",        "Ulises",      "Ulla",       "Ulrich",
    "Ulrika",      "Ulrike",     "Ulysses",    "Uma",         "Umar",       "Umberto",
    "Umeko",       "Umesh",      "Una",        "Urs",         "Ursula",     "Usama",
    "Usha",        "Usman",      "Uta",        "Ute",         "Uwe",        "Uzma",
    "Vadim",       "Vahid",      "Val",        "Valarie",     "Valentin",   "Valentina",
    "Valentine",   "Valentino",  "Valeria",    "Valerie",     "Valeriy",    "Valery",
    "Vance",       "Vanda",      "Vanesa",     "Vanessa",     "Vania",      "Vanita",
    "Vanna",       "Varsha",     "Varun",      "Vasil",       "Vasile",     "Vasiliki",
    "Vasilios",    "Vasilis",    "Vasily",     "Vassilis",    "Vasudev",    "Vaughan",
    "Vaughn",      "Veda",       "Vedant",     "Veena",       "Veera",      "Velma",
    "Venessa",     "Venita",     "Venkat",     "Venus",       "Vera",       "Verena",
    "Vern",        "Verna",      "Vernon",     "Verona",      "Veronica",   "Veronika",
    "Veronique",   "Vesta",      "Vianey",     "Vic",         "Vicente",    "Vicki",
    "Vickie",      "Vicky",      "Victor",     "Victoria",    "Vida",       "Vidal",
    "Vidya",       "Vijay",      "Vijaya",     "Vikas",       "Viki",       "Vikki",
    "Vikram",      "Viktor",     "Viktoria",   "Viktoriya",   "Vilas",      "Vilhelm",
    "Vilma",       "Vimal",      "Vina",       "Vinay",       "Vince",      "Vincent",
    "Vincenza",    "Vincenzo",   "Vinita",     "Vinnie",      "Vinny",      "Vinod",
    "Viola",       "Violeta",    "Violette",   "Vipin",       "Vipul",      "Virgil",
    "Virgilio",    "Virginia",   "Vishal",     "Vishnu",      "Vita",       "Vitali",
    "Vitaliy",     "Vitaly",     "Vito",       "Vittoria",    "Vittorio",   "Vivek",
    "Vivian",      "Viviana",    "Vivien",     "Vivienne",    "Vlad",       "Vladimir",
    "Vladislav",   "Volker",     "Vonda",      "Wael",        "Wai",        "Waldemar",
    "Waldo",       "Waleed",     "Walid",      "Wallace",     "Wally",      "Walter",
    "Walton",      "Waltraud",   "Wanda",      "Warner",      "Warren",     "Waseem",
    "Wasim",       "Wataru",     "Waylon",     "Wayne",       "Wei",        "Weldon",
    "Wen",         "Wendell",    "Wendi",      "Wendy",       "Werner",     "Wes",
    "Wesley",      "Weston",     "Whitney",    "Wiebke",      "Wieslaw",    "Wilber",
    "Wilbert",     "Wilbur",     "Wiley",      "Wilford",     "Wilfred",    "Wilfredo",
    "Wilhelmina",  "Willa",      "Willard",    "Willem",      "William",    "Willie",
    "Willis",      "Willy",      "Wilma",      "Wilmer",      "Wilson",     "Wilton",
    "Wim",         "Winford",    "Winfred",    "Winifred",    "Winnie",     "Winona",
    "Winston",     "Wojciech",   "Wolfgang",   "Woodrow",     "Woody",      "Wyatt",
    "Wylie",       "Wynona",     "Xander",     "Xanthe",      "Xavi",       "Xavier",
    "Xena",        "Xenia",      "Xia",        "Xian",        "Xiang",      "Xiao",
    "Xiaojing",    "Xiaoli",     "Xiaoming",   "Xiaoyan",     "Ximena",     "Xin",
    "Xing",        "Xiomara",    "Xochitl",    "Xuan",        "Xue",        "Yael",
    "Yahya",       "Yair",       "Yajaira",    "Yakov",       "Yakub",      "Yalda",
    "Yamila",      "Yamini",     "Yan",        "Yana",        "Yanet",      "Yang",
    "Yani",        "Yanick",     "Yanira",     "Yanis",       "Yann",       "Yannick",
    "Yannis",      "Yara",       "Yarden",     "Yareli",      "Yaretzi",    "Yaron",
    "Yaroslav",    "Yasemin",    "Yash",       "Yasir",       "Yasmeen",    "Yasmin",
    "Yasmina",     "Yasmine",    "Yasser",     "Yassine",     "Yasu",       "Yasuko",
    "Yasuo",       "Yasushi",    "Yates",      "Yazan",       "Yehuda",     "Yekaterina",
    "Yelena",      "Yemi",       "Yen",        "Yeon",        "Yesenia",    "Yetta",
    "Yevgeny",     "Yifan",      "Yiming",     "Yin",         "Ying",       "Yitzhak",
    "Yoav",        "Yoel",       "Yogesh",     "Yohan",       "Yohannes",   "Yoko",
    "Yolanda",     "Yolande",    "Yon",        "Yona",        "Yonah",      "Yong",
    "Yoni",        "Yoon",       "Yorick",     "Yosef",       "Yoshi",      "Yoshiaki",
    "Yoshie",      "Yoshihiko",  "Yoshihiro",  "Yoshiko",     "Yoshimi",    "Yoshio",
    "Yoshiro",     "Yoshiyuki",  "Youcef",     "Younes",      "Yousef",     "Youssef",
    "Yousuf",      "Yuan",       "Yue",        "Yuen",        "Yuga",       "Yui",
    "Yuichi",      "Yuji",       "Yuka",       "Yukari",      "Yuki",       "Yukiko",
    "Yukio",       "Yuko",       "Yul",        "Yulia",       "Yuliana",    "Yuma",
    "Yumi",        "Yumiko",     "Yun",        "Yuna",        "Yung",       "Yuri",
    "Yuria",       "Yuriko",     "Yuriy",      "Yury",        "Yusef",      "Yusuf",
    "Yuta",        "Yutaka",     "Yuto",       "Yuval",       "Yuya",       "Yuzuki",
    "Yvette",      "Yvonne",     "Zac",        "Zach",        "Zachariah",  "Zachary",
    "Zack",        "Zackary",    "Zada",       "Zahara",      "Zaheer",     "Zahir",
    "Zahira",      "Zahra",      "Zaid",       "Zaida",       "Zain",       "Zaina",
    "Zainab",      "Zaire",      "Zak",        "Zakaria",     "Zakariya",   "Zaki",
    "Zakia",       "Zakir",      "Zana",       "Zander",      "Zandra",     "Zane",
    "Zara",        "Zarah",      "Zaria",      "Zariah",      "Zarina",     "Zavier",
    "Zayd",        "Zayden",     "Zayn",       "Zaynab",      "Zeb",        "Zebulon",
    "Zed",         "Zeenat",     "Zeinab",     "Zelda",       "Zelia",      "Zella",
    "Zelma",       "Zena",       "Zenaida",    "Zenia",       "Zeno",       "Zenobia",
    "Zephyr",      "Zeta",       "Zhen",       "Zheng",       "Zhi",        "Zhong",
    "Zhou",        "Zhu",        "Zia",        "Ziad",        "Ziana",      "Zidan",
    "Zidane",      "Ziggy",      "Zina",       "Zineb",       "Zita",       "Ziva",
    "Ziyad",       "Zoe",        "Zoey",       "Zofia",       "Zoha",       "Zohaib",
    "Zohar",       "Zola",       "Zoltan",     "Zona",        "Zora",       "Zoraida",
    "Zoran",       "Zoya",       "Zsuzsanna",  "Zubair",      "Zula",       "Zuleika",
    "Zulema",      "Zuri",       "Zuzana",     "Zuzanna",     "Zvi"};
static int is_name_honorific(const char *word, size_t n)
{
   return sorted_word_contains(name_honorifics,
                               sizeof(name_honorifics) / sizeof(name_honorifics[0]), word, n);
}
static int is_non_person_word(const char *word, size_t n)
{
   return sorted_word_contains(name_non_person_words,
                               sizeof(name_non_person_words) / sizeof(name_non_person_words[0]),
                               word, n);
}
static int is_given_name(const char *word, size_t n)
{
   return sorted_word_contains(name_given_names,
                               sizeof(name_given_names) / sizeof(name_given_names[0]), word, n);
}
static int preceded_by_honorific(const char *text, size_t a)
{
   size_t i = a;
   while (i > 0 && text[i - 1] == ' ')
      --i;
   if (i == a || i == 0)
      return 0;
   if (text[i - 1] == '.')
      --i;
   size_t end = i;
   while (i > 0 && isalpha((unsigned char)text[i - 1]))
      --i;
   if (i == end)
      return 0;
   if (i > 0 && (isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_'))
      return 0;
   return is_name_honorific(text + i, end - i);
}
static int refine_name_span(const char *text, size_t n, size_t a, size_t *end_out)
{
   if (!valid_name_start(text, a))
      return 0;
   size_t b = *end_out;
   size_t w_start[4], w_end[4], count = 0;
   size_t pos = a;
   while (pos < b && count < 4)
   {
      size_t start = pos;
      while (pos < b && isalpha((unsigned char)text[pos]))
         ++pos;
      if (pos == start)
         return 0;
      w_start[count] = start;
      w_end[count] = pos;
      ++count;
      if (pos < b)
         ++pos; /* separator (' ' or '-') */
   }
   if (count < 2)
      return 0;
   if (is_non_person_word(text + w_start[0], w_end[0] - w_start[0]))
      return 0;
   if (!is_given_name(text + w_start[0], w_end[0] - w_start[0]) && !preceded_by_honorific(text, a))
      return 0;
   for (size_t j = 1; j < count; ++j)
   {
      const char *w = text + w_start[j];
      size_t wn = w_end[j] - w_start[j];
      if (is_non_person_word(w, wn) || is_name_honorific(w, wn))
      {
         count = j;
         break;
      }
   }
   while (count >= 2 && !valid_name_end(text, n, w_end[count - 1]))
      --count;
   if (count < 2)
      return 0;
   size_t final_end = w_end[count - 1];
   if (!memchr(text + a, ' ', final_end - a))
      return 0;
   *end_out = final_end;
   return 1;
}
static int intake_principal(char out[VAULT_PRINCIPAL_MAX])
{
   /* The KB owns verifier/scope resolution independently of the Server TLS
    * slot. Read its trusted host constructor; never request JSON identities. */
   if (kb_service_command_context)
   {
      cJSON *context = kb_service_command_context();
      const char *principal =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(context, "principal"));
      const char *transport =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(context, "transport_identity"));
      if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(context, "authenticated")) && principal &&
          principal[0] && transport && transport[0])
      {
         size_t n = strlen(principal), m = strlen(transport);
         unsigned char digest[SHA256_DIGEST_LENGTH];
         char *bound = malloc(n + m + 2);
         if (!bound)
         {
            cJSON_Delete(context);
            return -1;
         }
         memcpy(bound, principal, n + 1);
         memcpy(bound + n + 1, transport, m + 1);
         SHA256((unsigned char *)bound, n + m + 2, digest);
         free(bound);
         memcpy(out, "kb-content:", 11);
         for (size_t i = 0; i < sizeof(digest); ++i)
            snprintf(out + 11 + i * 2, 3, "%02x", digest[i]);
         cJSON_Delete(context);
         return 0;
      }
      cJSON_Delete(context);
   }
   const request_context_t *ctx = request_context_get ? request_context_get() : NULL;
   if (!ctx || !ctx->vault_principal[0] || ctx->vault_transport == ATTEST_NONE)
      return -1;
   snprintf(out, VAULT_PRINCIPAL_MAX, "%s", ctx->vault_principal);
   return 0;
}
static int vault_value(const char *value, size_t n, char out[50])
{
   char principal[VAULT_PRINCIPAL_MAX];
   if (intake_principal(principal) || !n || n > VALUE_MAX)
      return -1;
   unsigned char kek[VAULT_KEK_LEN], digest[EVP_MAX_MD_SIZE];
   char key[65], id[37], generation[VAULT_IMMUTABLE_GENERATION_CAP];
   char *secret = malloc(n + 1), *bound = NULL;
   int rc = -1;
   if (!secret)
      return -1;
   memcpy(secret, value, n);
   secret[n] = 0;
   size_t p = strlen(principal);
   bound = malloc(p + n + 2);
   if (!bound || vault_server_kek(kek) || vault_store_content_index_key(kek, key, sizeof(key)))
      goto done;
   memcpy(bound, principal, p + 1);
   memcpy(bound + p + 1, value, n);
   unsigned int length = 0;
   if (!HMAC(EVP_sha256(), key, 64, (unsigned char *)bound, p + 1 + n, digest, &length) ||
       length != 32)
      goto done;
   snprintf(id, sizeof(id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            digest[0], digest[1], digest[2], digest[3], digest[4], digest[5], (digest[6] & 15) | 64,
            digest[7], (digest[8] & 63) | 128, digest[9], digest[10], digest[11], digest[12],
            digest[13], digest[14], digest[15]);
   vault_create_once_result_t result = vault_service_create_server_wrap_once(
       principal, "private-content", id, secret, generation, sizeof(generation));
   if (result != VAULT_CREATE_ONCE_CREATED && result != VAULT_CREATE_ONCE_REPLAY)
      goto done;
   snprintf(out, 50, "[[vault:v1:%s]]", id);
   rc = 0;
done:
   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(key, sizeof(key));
   OPENSSL_cleanse(digest, sizeof(digest));
   OPENSSL_cleanse(secret, n);
   free(secret);
   if (bound)
   {
      OPENSSL_cleanse(bound, p + n + 2);
      free(bound);
   }
   return rc;
}
/* Serialized memory context contains protocol counters and timestamps. Keep
 * JSON numeric tokens byte-exact, just as the outer JSON intake does. String
 * values remain subject to the recognizers; parsing grants no authority. */
static unsigned char *json_number_bytes(const char *text, size_t n)
{
   unsigned char *numbers = calloc(n ? n : 1, 1);
   if (!numbers)
      return NULL;
   for (size_t i = 0; i < n; ++i)
   {
      if (text[i] != '{' && text[i] != '[')
         continue;
      const char *end = NULL;
      cJSON *value = cJSON_ParseWithOpts(text + i, &end, 0);
      if (!value || !end)
      {
         cJSON_Delete(value);
         continue;
      }
      cJSON_Delete(value);
      size_t limit = (size_t)(end - text);
      int quoted = 0;
      for (size_t k = i; k < limit; ++k)
      {
         if (text[k] == '\\' && quoted)
            ++k;
         else if (text[k] == '"')
            quoted = !quoted;
         else if (!quoted && (isdigit((unsigned char)text[k]) || text[k] == '-'))
         {
            do
            {
               numbers[k++] = 1;
            } while (k < limit && strchr("0123456789.eE+-", text[k]));
            --k;
         }
      }
      i = limit - 1;
   }
   return numbers;
}
int vault_content_protect_text(const char *text, char **safe)
{
   if (!safe)
      return -1;
   *safe = NULL;
   if (!text || strlen(text) > TEXT_MAX || !text_is_valid_utf8(text))
      return -1;
   pthread_once(&once, initialize);
   if (!ready)
      return -1;
   size_t n = strlen(text), at = 0, used = 0;
   if (uuid(text) || locator(text, n))
      return 0;
   char *out = malloc(TEXT_MAX + 1);
   if (!out)
      return -1;
   unsigned char *numbers = json_number_bytes(text, n);
   if (!numbers)
   {
      free(out);
      return -1;
   }
   int changed = 0;
   while (at < n)
   {
      size_t first = n, end = n;
      for (size_t i = 0; i < sizeof(compiled) / sizeof(compiled[0]); ++i)
      {
         regmatch_t match;
         size_t offset = at;
         while (offset < n && !regexec(&compiled[i], text + offset, 1, &match, 0))
         {
            size_t a = offset + (size_t)match.rm_so, b = offset + (size_t)match.rm_eo;
            if (i == 0)
               while (b > a && strchr(".!?", text[b - 1]))
                  --b;
            int numeric = i == 4 || i == 5 || i == 6 || i == 10;
            int valid = b > a && !inside_locator(text, a) && !(numeric && inside_uuid(text, a)) &&
                        (i != 0 || valid_email(text + a, b - a));
            if (i == 4 || i == 5)
            {
               unsigned char address[16];
               char candidate[64];
               if (b - a >= sizeof(candidate))
                  valid = 0;
               else
               {
                  memcpy(candidate, text + a, b - a);
                  candidate[b - a] = 0;
                  valid = valid &&
                          inet_pton(i == 4 ? AF_INET : AF_INET6, candidate, address) == 1 &&
                          (!a || (!isalnum((unsigned char)text[a - 1]) && text[a - 1] != '_')) &&
                          (b == n || (!isalnum((unsigned char)text[b]) && text[b] != '_'));
               }
            }
            if (i == 6)
            {
               size_t digits = 0;
               for (size_t k = a; k < b; ++k)
                  digits += isdigit((unsigned char)text[k]) != 0;
               /* E.164 phone numbers stop at 15 digits. Longer protocol IDs
                * must retain their bytes; grouped payment cards have their
                * own recognizer rather than borrowing the phone rule. */
               int separated =
                   (!a || (!isalnum((unsigned char)text[a - 1]) && text[a - 1] != '_')) &&
                   (b == n || (!isalnum((unsigned char)text[b]) && text[b] != '_'));
               valid = valid && digits >= 9 && digits <= 15 && !numbers[a] &&
                       (text[a] == '+' || separated);
            }
            if (i == 9)
               valid = valid && refine_name_span(text, n, a, &b);
            if (valid && (a < first || (a == first && b > end)))
            {
               first = a;
               end = b;
            }
            if (valid || b <= offset)
               break;
            if (i == 9)
            {
               size_t next = a + 1;
               while (next < n && (isalnum((unsigned char)text[next]) || text[next] == '_'))
                  ++next;
               offset = next;
               continue;
            }
            offset = b;
         }
      }
      if (used + first - at > TEXT_MAX)
         goto fail;
      memcpy(out + used, text + at, first - at);
      used += first - at;
      if (first == n)
         break;
      at = first;
      while (at < end)
      {
         size_t count = end - at;
         if (count > VALUE_MAX)
            count = VALUE_MAX;
         while (count && ((unsigned char)text[at + count] & 0xc0) == 0x80)
            --count;
         char reference[50];
         if (!count || used + REF_BYTES > TEXT_MAX || vault_value(text + at, count, reference))
            goto fail;
         memcpy(out + used, reference, REF_BYTES);
         used += REF_BYTES;
         at += count;
         changed = 1;
      }
   }
   out[used] = 0;
   free(numbers);
   if (changed)
      *safe = out;
   else
      free(out);
   return 0;
fail:
   free(numbers);
   OPENSSL_cleanse(out, TEXT_MAX + 1);
   free(out);
   return -1;
}

static int sensitive_binding(const char *label)
{
   if (!label || !label[0] || strlen(label) > TEXT_MAX || vault_content_privacy_ready())
      return 0;
   size_t n = strlen(label);
   char *probe = malloc(n + 3);
   if (!probe)
      return -1;
   memcpy(probe, label, n);
   memcpy(probe + n, "=x", 3);
   regmatch_t match;
   int result = regexec(&compiled[1], probe, 1, &match, 0) == 0;
   free(probe);
   return result;
}
static int protect_value(const char *value, char **out)
{
   *out = NULL;
   size_t n = strlen(value), at = 0, used = 0;
   if (!n)
      return 0;
   if (n > TEXT_MAX)
      return -1;
   char *safe = malloc(TEXT_MAX + 1);
   if (!safe)
      return -1;
   while (at < n)
   {
      size_t count = n - at;
      if (count > VALUE_MAX)
         count = VALUE_MAX;
      while (count && ((unsigned char)value[at + count] & 0xc0) == 0x80)
         --count;
      char reference[50];
      if (!count || used + REF_BYTES > TEXT_MAX || vault_value(value + at, count, reference))
      {
         free(safe);
         return -1;
      }
      memcpy(safe + used, reference, REF_BYTES);
      used += REF_BYTES;
      at += count;
   }
   safe[used] = 0;
   *out = safe;
   return 0;
}

/* Rewrite selected JSON string tokens, retaining every other original byte,
 * including integer/version tokens above 2^53. This is not an authority parser. */
int vault_content_protect_json(const char *json, char **safe)
{
   if (!safe)
      return -1;
   *safe = NULL;
   if (!json || strlen(json) > 16u * TEXT_MAX || !text_is_valid_utf8(json))
      return -1;
   cJSON *valid = cJSON_ParseWithOpts(json, NULL, 1);
   if (!valid)
      return -1;
   const char *binding = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(valid, "key"));
   int private_binding = sensitive_binding(binding);
   if (private_binding < 0)
   {
      cJSON_Delete(valid);
      return -1;
   }
   cJSON_Delete(valid);
   static const char *fields[] = {"content",        "key",        "new_content", "input",
                                  "prompt",         "message",    "text",        "query",
                                  "queries",        "keywords",   "task",        "task_hint",
                                  "source_session", "session_id", "use_cases",   "entity",
                                  "instructions",   "system",     "description", NULL};
   size_t n = strlen(json), copied = 0, used = 0;
   char field[128] = "", *out = malloc(16u * TEXT_MAX + 1);
   if (!out)
      return -1;
   for (size_t i = 0; i < n; ++i)
   {
      if (json[i] != '"')
         continue;
      size_t end = i + 1;
      while (end < n && json[end] != '"')
      {
         if (json[end] == '\\')
         {
            if (end + 5 < n && json[end + 1] == 'u' && !memcmp(json + end + 2, "0000", 4))
               goto fail;
            ++end;
         }
         ++end;
      }
      if (end >= n)
         goto fail;
      cJSON *token = cJSON_ParseWithLength(json + i, end - i + 1);
      const char *value = cJSON_GetStringValue(token);
      if (!value)
      {
         cJSON_Delete(token);
         goto fail;
      }
      size_t next = end + 1;
      while (next < n && isspace((unsigned char)json[next]))
         ++next;
      int property = next < n && json[next] == ':';
      int selected = property;
      if (!property)
         for (int f = 0; fields[f]; ++f)
            selected |= !strcmp(field, fields[f]);
      char *replacement = NULL;
      int rc = 0;
      if (selected)
      {
         if (private_binding &&
             (!strcmp(field, "content") || !strcmp(field, "new_content") ||
              !strcmp(field, "key")) &&
             !property)
         {
            rc = protect_value(value, &replacement);
         }
         else
            rc = vault_content_protect_text(value, &replacement);
      }
      if (property)
         snprintf(field, sizeof(field), "%s", value);
      if (rc)
      {
         cJSON_Delete(token);
         free(replacement);
         goto fail;
      }
      if (replacement)
      {
         cJSON *escaped = cJSON_CreateString(replacement);
         char *encoded = escaped ? cJSON_PrintUnformatted(escaped) : NULL;
         cJSON_Delete(escaped);
         free(replacement);
         size_t count = encoded ? strlen(encoded) : 0;
         if (!encoded || used + i - copied + count > 16u * TEXT_MAX)
         {
            free(encoded);
            cJSON_Delete(token);
            goto fail;
         }
         memcpy(out + used, json + copied, i - copied);
         used += i - copied;
         memcpy(out + used, encoded, count);
         used += count;
         copied = end + 1;
         free(encoded);
      }
      cJSON_Delete(token);
      i = end;
   }
   if (!copied)
   {
      free(out);
      return 0;
   }
   if (used + n - copied > 16u * TEXT_MAX)
      goto fail;
   memcpy(out + used, json + copied, n - copied);
   used += n - copied;
   out[used] = 0;
   *safe = out;
   return 0;
fail:
   OPENSSL_cleanse(out, 16u * TEXT_MAX + 1);
   free(out);
   return -1;
}

int vault_content_resolve_text(const char *text, char **resolved)
{
   if (!resolved)
      return -1;
   *resolved = NULL;
   if (!text || !strstr(text, REF_PREFIX))
      return 0;
   pthread_once(&once, initialize);
   if (!ready)
      return 0;
   char principal[VAULT_PRINCIPAL_MAX];
   if (intake_principal(principal) != 0)
      return 0;
   size_t n = strlen(text);
   size_t cap = n + 256;
   char *out = malloc(cap);
   if (!out)
      return -1;
   size_t used = 0;
   int changed = 0;
   const size_t pfx_len = sizeof(REF_PREFIX) - 1;
   const size_t tok_len = pfx_len + 36 + 2;
   size_t i = 0;
   while (i < n)
   {
      if (i + tok_len <= n && memcmp(text + i, REF_PREFIX, pfx_len) == 0 &&
          text[i + pfx_len + 36] == ']' && text[i + pfx_len + 37] == ']')
      {
         char id[37];
         memcpy(id, text + i + pfx_len, 36);
         id[36] = '\0';
         if (uuid(id))
         {
            char secret[VALUE_MAX + 1];
            vault_status_t st =
                vault_service_get_private_content(principal, id, secret, sizeof(secret));
            if (st == VAULT_OK)
            {
               size_t slen = strlen(secret);
               if (used + slen + 1 > cap)
               {
                  size_t ncap = (used + slen + 1) * 2;
                  if (ncap > 16u * TEXT_MAX)
                  {
                     OPENSSL_cleanse(secret, sizeof(secret));
                     goto fail;
                  }
                  char *grown = realloc(out, ncap);
                  if (!grown)
                  {
                     OPENSSL_cleanse(secret, sizeof(secret));
                     goto fail;
                  }
                  out = grown;
                  cap = ncap;
               }
               memcpy(out + used, secret, slen);
               used += slen;
               OPENSSL_cleanse(secret, sizeof(secret));
               changed = 1;
               i += tok_len;
               continue;
            }
         }
      }
      if (used + 2 > cap)
      {
         size_t ncap = cap * 2;
         if (ncap > 16u * TEXT_MAX)
            goto fail;
         char *grown = realloc(out, ncap);
         if (!grown)
            goto fail;
         out = grown;
         cap = ncap;
      }
      out[used++] = text[i++];
   }
   if (!changed)
   {
      free(out);
      return 0;
   }
   out[used] = '\0';
   *resolved = out;
   return 0;
fail:
   OPENSSL_cleanse(out, used);
   free(out);
   return -1;
}

static int resolve_json_node(cJSON *node, int *changed, int *blocked)
{
   if (!node)
      return 0;
   if (cJSON_IsString(node) && node->valuestring && strstr(node->valuestring, REF_PREFIX))
   {
      char *rep = NULL;
      if (vault_content_resolve_text(node->valuestring, &rep) != 0)
         return -1;
      if (rep)
      {
         free(node->valuestring);
         node->valuestring = rep;
         *changed = 1;
      }
      if (strstr(node->valuestring, REF_PREFIX))
         *blocked = 1;
      return 0;
   }
   if (cJSON_IsArray(node))
   {
      cJSON *child = node->child;
      while (child)
      {
         cJSON *next = child->next;
         int elem_blocked = 0;
         if (resolve_json_node(child, changed, &elem_blocked) != 0)
            return -1;
         if (elem_blocked)
         {
            cJSON_Delete(cJSON_DetachItemViaPointer(node, child));
            *changed = 1;
         }
         child = next;
      }
      return 0;
   }
   for (cJSON *child = node->child; child; child = child->next)
   {
      if (resolve_json_node(child, changed, blocked) != 0)
         return -1;
   }
   return 0;
}

int vault_content_resolve_json(const char *json, char **resolved)
{
   if (!resolved)
      return -1;
   *resolved = NULL;
   if (!json || !strstr(json, REF_PREFIX))
      return 0;
   cJSON *doc = cJSON_Parse(json);
   if (!doc)
      return 0;
   int changed = 0, blocked = 0;
   if (resolve_json_node(doc, &changed, &blocked) != 0)
   {
      cJSON_Delete(doc);
      return -1;
   }
   if (blocked)
   {
      cJSON_Delete(doc);
      return 1;
   }
   if (!changed)
   {
      cJSON_Delete(doc);
      return 0;
   }
   char *printed = cJSON_PrintUnformatted(doc);
   cJSON_Delete(doc);
   if (!printed)
      return -1;
   *resolved = printed;
   return 0;
}
