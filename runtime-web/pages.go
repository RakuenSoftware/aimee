package main

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"html"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"
)

var spaHTML []byte

const fallbackSPA = `<!DOCTYPE html><html><head><meta charset="utf-8"><title>aimee</title>
<style>body{font-family:system-ui;background:#111;color:#aaa;display:flex;align-items:center;justify-content:center;height:100vh;margin:0}</style>
</head><body><p>SPA not built. Run <code>cd frontend && npm run build</code> then restart aimee-runtime-web.</p></body></html>`

// initSPA loads the React SPA from cfg.spaPath or auto-discovers it.
func initSPA(cfg *config) error {
	path := cfg.spaPath
	if path == "" {
		// Try adjacent to binary first, then repo-relative locations.
		exe, _ := os.Executable()
		candidates := []string{
			filepath.Join(filepath.Dir(exe), "frontend", "dist", "index.html"),
			filepath.Join(filepath.Dir(exe), "..", "frontend", "dist", "index.html"),
		}
		for _, c := range candidates {
			if _, err := os.Stat(c); err == nil {
				path = c
				break
			}
		}
	}

	if path == "" {
		spaHTML = []byte(fallbackSPA)
		log.Printf("aimee-runtime-web: SPA not found, serving fallback page (use --spa to specify path)")
		return nil
	}

	b, err := os.ReadFile(path)
	if err != nil {
		spaHTML = []byte(fallbackSPA)
		log.Printf("aimee-runtime-web: SPA read error (%v), serving fallback", err)
		return nil
	}
	spaHTML = b
	log.Printf("aimee-runtime-web: loaded SPA from %s (%d bytes)", path, len(b))
	return nil
}

const loginHTML = `<!DOCTYPE html><html><head><meta charset='utf-8'>
<title>aimee - login</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:system-ui;background:#111;color:#eee;display:flex;
justify-content:center;align-items:center;min-height:100vh}
.card{background:#1a1a2e;border-radius:12px;padding:32px;width:360px;
border:1px solid #333}
h1{font-size:22px;color:#8cf;margin-bottom:24px;text-align:center}
label{display:block;font-size:13px;color:#888;margin-bottom:4px}
input{width:100%;padding:10px 12px;background:#111;color:#eee;border:1px solid #444;
border-radius:6px;font-size:14px;margin-bottom:16px}
input:focus{outline:none;border-color:#8cf}
button{width:100%;padding:10px;background:#234;color:#8cf;border:1px solid #456;
border-radius:6px;font-size:14px;cursor:pointer}
button:hover{background:#345}
.error{color:#f44;font-size:13px;margin-bottom:12px;text-align:center}
</style></head><body>
<div class='card'>
<h1>aimee</h1>
<div id='err' class='error'></div>
<form id='f'>
<label>Username</label>
<input name='username' type='text' autocomplete='username' autofocus required>
<label>Password</label>
<input name='password' type='password' autocomplete='current-password' required>
<button type='submit'>Sign in</button>
</form></div>
<script>
if(location.search.includes('error=1'))
  document.getElementById('err').textContent='Invalid credentials';
document.getElementById('f').addEventListener('submit',async function(e){
  e.preventDefault();
  const fd=new FormData(this);
  const r=await fetch('/api/auth/login',{method:'POST',
    headers:{'Content-Type':'application/json'},
    body:JSON.stringify({username:fd.get('username'),password:fd.get('password')})
  });
  if(r.ok){location.href='/chat';}
  else{document.getElementById('err').textContent='Invalid credentials';}
});
</script></body></html>`

const trustedProxyLoginHTML = `<!DOCTYPE html><html><head><meta charset='utf-8'>
<title>aimee - host authentication</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:system-ui;background:#111;color:#eee;display:flex;
justify-content:center;align-items:center;min-height:100vh}
.card{background:#1a1a2e;border-radius:12px;padding:32px;width:420px;
border:1px solid #333;text-align:center}
h1{font-size:22px;color:#8cf;margin-bottom:14px}
p{font-size:14px;color:#bbb;line-height:1.5}
</style></head><body>
<div class='card'>
<h1>aimee embedded</h1>
<p>Authentication is managed by the host reverse proxy. Sign in through the host portal to access this dashboard.</p>
</div></body></html>`

var trustedProxyLoginCSP = contentSecurityPolicy([]byte(trustedProxyLoginHTML))

func buildLoginPage(cfg *config) string {
	page := loginHTML
	if cfg != nil && cfg.basePath != "" {
		page = strings.ReplaceAll(page, "'/api/auth/login'", fmt.Sprintf("'%s'", cfg.withBasePath("/api/auth/login")))
	}
	if cfg != nil && (cfg.isEmbedded() || cfg.basePath != "") {
		page = strings.ReplaceAll(page, "location.href='/chat'", fmt.Sprintf("location.href='%s'", cfg.landingPath()))
	}
	return page
}

func (s *server) handleLogin(w http.ResponseWriter, r *http.Request) {
	if s.trustedProxy != nil {
		if _, ok := s.trustedProxy.Authenticate(r); ok {
			http.Redirect(w, r, s.cfg.landingPath(), http.StatusFound)
			return
		}
		w.Header().Set("Content-Security-Policy", trustedProxyLoginCSP)
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		fmt.Fprint(w, trustedProxyLoginHTML)
		return
	}

	// Already logged in -> redirect to profile landing page (/dashboard in embedded, /chat in full).
	if cookie, err := r.Cookie("session"); err == nil {
		if _, err := s.sessions.ValidateSession(cookie.Value); err == nil {
			http.Redirect(w, r, s.cfg.landingPath(), http.StatusFound)
			return
		}
	}

	page := s.loginPage
	csp := s.loginCSP
	if page == "" {
		page = buildLoginPage(s.cfg)
		csp = contentSecurityPolicy([]byte(page))
	} else if csp == "" {
		csp = contentSecurityPolicy([]byte(page))
	}
	w.Header().Set("Content-Security-Policy", csp)
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	fmt.Fprint(w, page)
}

func (s *server) handleLogout(w http.ResponseWriter, r *http.Request) {
	if cookie, err := r.Cookie("session"); err == nil {
		s.sessions.DeleteSession(cookie.Value)
	}

	s.setSessionCookie(w, r, "", -1)

	http.Redirect(w, r, s.cfg.withBasePath("/login"), http.StatusFound)
}

func buildSPAWithETag(raw []byte, basePath string) ([]byte, string) {
	body := raw
	if basePath != "" {
		meta := fmt.Sprintf(`<meta name="aimee-base-path" content="%s">`, html.EscapeString(basePath))
		body = []byte(strings.Replace(string(body), "<head>", "<head>"+meta, 1))
	}
	sum := sha256.Sum256(body)
	return body, `"` + hex.EncodeToString(sum[:16]) + `"`
}

// etagMatches checks RFC 9110 §13.1.2 If-None-Match weak comparison across
// comma-separated tags (nginx gzip commonly weakens ETags to W/"...").
func etagMatches(header, etag string) bool {
	if etag == "" || strings.TrimSpace(header) == "" {
		return false
	}
	want := strings.TrimPrefix(strings.TrimSpace(etag), "W/")
	for _, part := range strings.Split(header, ",") {
		cand := strings.TrimSpace(part)
		if cand == "*" || strings.TrimPrefix(cand, "W/") == want {
			return true
		}
	}
	return false
}

// handleSPA serves the React SPA with strong ETag revalidation so browsers
// validate freshness after redeploys while avoiding 750+ KiB re-downloads when
// the bundle has not changed.
func (s *server) handleSPA(w http.ResponseWriter, r *http.Request) {
	body := s.spaBody
	etag := s.spaETag
	csp := s.spaCSP
	if len(body) == 0 {
		basePath := ""
		if s.cfg != nil {
			basePath = s.cfg.basePath
		}
		body, etag = buildSPAWithETag(spaHTML, basePath)
		csp = contentSecurityPolicy(body)
	}
	w.Header().Set("Content-Security-Policy", csp)
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Add("Vary", "Accept-Encoding")
	if etag != "" {
		w.Header().Set("ETag", etag)
		if etagMatches(r.Header.Get("If-None-Match"), etag) {
			w.WriteHeader(http.StatusNotModified)
			return
		}
	}
	if acceptsGzip(r) && len(s.spaBodyGzip) > 0 {
		w.Header().Set("Content-Encoding", "gzip")
		w.Write(s.spaBodyGzip)
		return
	}
	w.Write(body)
}
