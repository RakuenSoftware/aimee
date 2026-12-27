package runtime

import (
	"context"
	"strings"
	"unicode/utf8"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- the web page cache ---------------------------------------------------------

const (
	// Reading a page marks it used, which is what the eviction order reads.
	// One statement, so a read cannot record a hit it did not serve.
	webPageGetSQL = `UPDATE web_page_cache
	                    SET last_used_at = now()
	                  WHERE url = $1
	              RETURNING body,
	                        EXTRACT(EPOCH FROM (now() - fetched_at))::bigint,
	                        pinned_addr`

	webPagePutSQL = `INSERT INTO web_page_cache (url, body, byte_len, pinned_addr,
	                                             fetched_at, last_used_at)
	                 VALUES ($1, $2, length($2), $3, now(), now())
	                 ON CONFLICT (url) DO UPDATE SET
	                     body         = EXCLUDED.body,
	                     byte_len     = EXCLUDED.byte_len,
	                     pinned_addr  = EXCLUDED.pinned_addr,
	                     fetched_at   = now(),
	                     last_used_at = now()`

	webPageDropSQL = `DELETE FROM web_page_cache WHERE url = $1`
)

func webPageGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	key, ok := canonicalURL(f[0])
	if !ok {
		return store.StatusMissing, nil, nil
	}
	var body, pinned string
	var age int64
	err := q.QueryRow(ctx, webPageGetSQL, key).Scan(&body, &age, &pinned)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{body, store.I64toa(age), pinned}, nil
}

func webPagePut(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	key, ok := canonicalURL(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, webPagePutSQL, key, f[1], f[2]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func webPageDrop(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	key, ok := canonicalURL(f[0])
	if !ok {
		return store.StatusMissing, nil, nil
	}
	return famutil.TouchedOrMissing(ctx, q, webPageDropSQL, key)
}

// canonicalURL normalises a URL so two spellings of the same page share one
// cache entry. It reports false for a URL the cache must not key on at all.
//
// This touches no table: it is string handling that lives here because the wire
// routed it here, like the clarify scoring in the conversation family.
//
// It mirrors the C original, refusals included. A scheme that is not
// http/https, or an empty or oversized authority, is REFUSED rather than passed
// through: every caller treats that as "do not cache this page", and handing
// the raw string back would instead cache it under a key nothing else produces.
func canonicalURL(raw string) (string, bool) {
	sep := strings.Index(raw, "://")
	if sep < 0 || sep >= 8 {
		return "", false
	}
	scheme := strings.ToLower(raw[:sep])
	if scheme != "http" && scheme != "https" {
		return "", false
	}
	rest := raw[sep+3:]
	tail := ""
	if cut := strings.IndexAny(rest, "/?#"); cut >= 0 {
		rest, tail = rest[:cut], rest[cut:]
	}
	if len(rest) == 0 || len(rest) >= 256 {
		return "", false
	}
	host := strings.ToLower(rest)
	// Suppress a default port so :443 and the bare host are one entry. A colon
	// inside an IPv6 literal is not a port separator.
	if colon := strings.LastIndex(host, ":"); colon >= 0 && !strings.Contains(host[colon:], "]") {
		dflt := 80
		if scheme == "https" {
			dflt = 443
		}
		if leadingInt(host[colon+1:]) == dflt {
			host = host[:colon]
		}
	}
	// Path and query verbatim; the fragment is dropped -- it never goes on the
	// wire, so keying on it would store the same bytes twice.
	if hash := strings.IndexByte(tail, '#'); hash >= 0 {
		tail = tail[:hash]
	}
	if len(tail) > 2047 {
		tail = truncateBytesAtRune(tail, 2047)
	}
	if tail == "" {
		tail = "/"
	}
	return scheme + "://" + host + tail, true
}

// truncateBytesAtRune cuts s to at most max BYTES without splitting a rune.
func truncateBytesAtRune(s string, max int) string {
	if len(s) <= max {
		return s
	}
	cut := max
	for cut > 0 && !utf8.RuneStart(s[cut]) {
		cut--
	}
	return s[:cut]
}

// leadingInt reads the leading decimal run the way C's atoi() does: the C
// compared atoi(port) against the default, so ":443" and ":0443" both suppress.
func leadingInt(s string) int {
	n := 0
	for i := 0; i < len(s) && s[i] >= '0' && s[i] <= '9'; i++ {
		n = n*10 + int(s[i]-'0')
		if n > 1<<20 {
			return -1
		}
	}
	return n
}

// webPageCanonicalURL replies with TWO cells: the canonical form and the rc the
// C entry point returned. The catalog declares only the first, but the C server
// emitted both and the C client still reads both, so the wire is two wide.
func webPageCanonicalURL(_ context.Context, _ store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	canon, ok := canonicalURL(f[0])
	if !ok {
		return store.StatusOK, []string{"", "-1"}, nil
	}
	return store.StatusOK, []string{canon, "0"}, nil
}
