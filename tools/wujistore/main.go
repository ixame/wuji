// wujistored: on-device App Store account login and IPA install for wuji.
//
// It serves a small loopback web UI from Safari and runs the same tool chain
// as ios-hyper installerd's GET path: ipatool login/download -> unfairplay
// setup/decrypt -> wuji's AppSync unixnu-appinst. Passwords only go to
// ipatool through stdin; nothing from a request body is logged.
package main

import (
	"bufio"
	"bytes"
	"compress/gzip"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
)

// enrollmentBlob is set at build time (-ldflags -X main.enrollmentBlob=...) from
// the private Mac enrollment snapshot. It is never stored in the repository.
var enrollmentBlob string

const maxOutput = 12000

var bundleID = regexp.MustCompile(`^[A-Za-z0-9._-]+$`)

type config struct {
	root, payload, enrollment, ipatool, unfairplay, appinst, appopen, model, home, socket string
}

func envOr(name, fallback string) string {
	if value := os.Getenv(name); value != "" {
		return value
	}
	return fallback
}

func loadConfig() config {
	root := envOr("WUJI_STORE_ROOT", "/var/mobile/Library/WujiStore")
	payload := envOr("WUJI_STORE_PAYLOAD", "/private/var/ngpu/appstore")
	return config{
		root: root, payload: payload,
		enrollment: envOr("WUJI_ENROLLMENT", filepath.Join(root, "enrollment.snapshot")),
		ipatool:    envOr("WUJI_IPATOOL", "/usr/libexec/ipatool"),
		unfairplay: envOr("WUJI_UNFAIRPLAY", "/usr/libexec/unfairplay"),
		appinst:    envOr("WUJI_APPINST", "/usr/libexec/unixnu-appinst"),
		appopen:    envOr("WUJI_APPOPEN", "/usr/libexec/wuji-appopen"),
		model:      envOr("WUJI_STORE_MODEL", filepath.Join(root, "model")),
		home:       envOr("WUJI_STORE_HOME", filepath.Join(root, "home")),
		socket:     envOr("WUJI_INSTALLER_SOCKET", "/var/run/com.ioshyper.installerd.sock"),
	}
}

type store struct {
	cfg config

	mu       sync.Mutex
	busy     bool
	step     string
	message  string
	logs     []string
	loggedIn bool
}

type status struct {
	Busy     bool     `json:"busy"`
	Step     string   `json:"step"`
	Message  string   `json:"message"`
	Logs     []string `json:"logs"`
	LoggedIn bool     `json:"logged_in"`
}

type loginRequest struct {
	Email    string `json:"email"`
	Password string `json:"password"`
	Code     string `json:"code"`
}

type loginResponse struct {
	OK      bool   `json:"ok"`
	Need2FA bool   `json:"need_2fa"`
	Message string `json:"message"`
}

func sha256File(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func writePrivate(path string, data []byte, mode os.FileMode) error {
	tmp := path + ".new"
	if err := os.WriteFile(tmp, data, mode); err != nil {
		return err
	}
	if err := os.Chmod(tmp, mode); err != nil {
		os.Remove(tmp)
		return err
	}
	if err := os.Rename(tmp, path); err != nil {
		os.Remove(tmp)
		return err
	}
	return nil
}

func gunzipFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	zr, err := gzip.NewReader(in)
	if err != nil {
		return err
	}
	defer zr.Close()
	tmp := dst + ".new"
	out, err := os.OpenFile(tmp, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o700)
	if err != nil {
		return err
	}
	if _, err = io.Copy(out, zr); err != nil {
		out.Close()
		os.Remove(tmp)
		return err
	}
	if err = out.Close(); err != nil {
		os.Remove(tmp)
		return err
	}
	if err = os.Chmod(tmp, 0o755); err != nil {
		os.Remove(tmp)
		return err
	}
	return os.Rename(tmp, dst)
}

// preparePrivateState creates the private directories and verifies the two
// iOS tools carried (zlib-compressed by the addon format) under
// /private/var/ngpu/appstore. The enrollment snapshot is embedded at build
// time and written mode 0600; it never goes through public addon storage.
func preparePrivateState(c config) error {
	for _, dir := range []string{c.root, c.home, c.model, filepath.Join(c.root, "tmp")} {
		if err := os.MkdirAll(dir, 0o700); err != nil {
			return err
		}
		_ = os.Chmod(dir, 0o700)
	}
	_ = os.Chmod(c.root, 0o700)
	for _, name := range []string{c.ipatool, c.unfairplay} {
		if info, err := os.Stat(name); err != nil || info.Size() == 0 {
			return fmt.Errorf("missing iOS tool %s", name)
		}
	}
	if enrollmentBlob != "" {
		data, err := base64.StdEncoding.DecodeString(enrollmentBlob)
		if err != nil {
			return fmt.Errorf("decode embedded enrollment: %w", err)
		}
		existing, _ := os.ReadFile(c.enrollment)
		if !bytes.Equal(existing, data) {
			if err := writePrivate(c.enrollment, data, 0o600); err != nil {
				return fmt.Errorf("write enrollment: %w", err)
			}
		}
		_ = os.Chmod(c.enrollment, 0o600)
	}
	if _, err := os.Stat(c.enrollment); err != nil {
		return fmt.Errorf("enrollment snapshot missing at %s", c.enrollment)
	}
	if _, err := os.Stat(c.appinst); err != nil {
		return fmt.Errorf("AppSync installer missing at %s", c.appinst)
	}
	if _, err := os.Stat(c.appopen); err != nil {
		return fmt.Errorf("app launcher missing at %s", c.appopen)
	}
	return nil
}

func (s *store) command(timeout time.Duration, stdin string, name string, args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	cmd := exec.CommandContext(ctx, name, args...)
	env := os.Environ()
	for key, value := range map[string]string{"HOME": s.cfg.home, "TMPDIR": filepath.Join(s.cfg.root, "tmp")} {
		prefix := key + "="
		out := make([]string, 0, len(env)+1)
		for _, entry := range env {
			if !strings.HasPrefix(entry, prefix) {
				out = append(out, entry)
			}
		}
		env = append(out, prefix+value)
	}
	cmd.Env = env
	if stdin != "" {
		cmd.Stdin = strings.NewReader(stdin)
	}
	var out bytes.Buffer
	cmd.Stdout = &out
	cmd.Stderr = &out
	err := cmd.Run()
	text := out.String()
	if len(text) > maxOutput {
		text = text[len(text)-maxOutput:]
	}
	if err != nil {
		return text, fmt.Errorf("%s: %w", filepath.Base(name), err)
	}
	return text, nil
}

func (s *store) logLocked(line string) {
	s.logs = append(s.logs, line)
	if len(s.logs) > 60 {
		s.logs = s.logs[len(s.logs)-60:]
	}
}

func (s *store) setLocked(step, message string) {
	s.step, s.message = step, message
	if message != "" {
		s.logLocked(message)
	}
}

func (s *store) status() status {
	s.mu.Lock()
	defer s.mu.Unlock()
	logs := append([]string(nil), s.logs...)
	return status{s.busy, s.step, s.message, logs, s.loggedIn}
}

func (s *store) apiStatus(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, s.status())
}

func oneLine(value string) string {
	value = strings.TrimSpace(strings.ReplaceAll(strings.ReplaceAll(value, "\r", " "), "\n", " "))
	if len(value) > 500 {
		value = value[:500]
	}
	return value
}

func looksNotSignedIn(output string) bool {
	value := strings.ToLower(output)
	for _, text := range []string{"not logged in", "login required", "auth login", "failed to read account",
		"failed to get account", "item not found", "password token", "unauthorized"} {
		if strings.Contains(value, text) {
			return true
		}
	}
	return false
}

func (s *store) ipatoolAccount() map[string]any {
	out, err := s.command(30*time.Second, "", s.cfg.ipatool, "auth", "info", "--format", "json", "--non-interactive")
	if err != nil {
		return nil
	}
	for _, line := range strings.Split(out, "\n") {
		var value map[string]any
		if json.Unmarshal([]byte(line), &value) != nil {
			continue
		}
		if text, _ := value["email"].(string); text != "" {
			return value
		}
	}
	return nil
}

func (s *store) accountFromIPATool() (email, name string) {
	value := s.ipatoolAccount()
	if value == nil {
		return "", ""
	}
	email, _ = value["email"].(string)
	name, _ = value["name"].(string)
	return email, name
}

func (s *store) apiStorefront(w http.ResponseWriter, r *http.Request) {
	country := ""
	if value := s.ipatoolAccount(); value != nil {
		if storefront, _ := value["storeFront"].(string); storefront != "" {
			if at := strings.IndexByte(storefront, '-'); at >= 0 {
				storefront = storefront[:at]
			}
			country = storefrontCountries[storefront]
		}
	}
	writeJSON(w, http.StatusOK, map[string]string{"country": country})
}

func (s *store) apiOpen(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost && r.Method != http.MethodGet {
		writeJSON(w, http.StatusMethodNotAllowed, loginResponse{Message: "GET or POST only"})
		return
	}
	bundle := r.URL.Query().Get("bundle")
	if !bundleID.MatchString(bundle) {
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: "invalid bundle identifier"})
		return
	}
	out, err := s.command(20*time.Second, "", s.cfg.appopen, bundle)
	if err != nil {
		writeJSON(w, http.StatusBadGateway, loginResponse{Message: oneLine(out + " " + err.Error())})
		return
	}
	writeJSON(w, http.StatusOK, loginResponse{OK: true, Message: oneLine(out)})
}

/* installerConn speaks ios-hyper's installerd socket protocol:
 *   ACCOUNT -> name NAME / done EMAIL or error needlogin
 *   LOGIN base64("EMAIL\nPASSWORD\n[CODE]") -> done EMAIL | need2fa | error TEXT
 *   GET BUNDLEID SIZE -> progress N TEXT ... / done BUNDLEID | error TEXT
 *   INSTALL /path.ipa -> progress N TEXT ... / done BUNDLEID | error TEXT
 * storepages.m is the client. */
func (s *store) installerConn(c net.Conn) {
	defer c.Close()
	scanner := bufio.NewScanner(c)
	scanner.Buffer(make([]byte, 512), 1<<20)
	if !scanner.Scan() {
		return
	}
	line := strings.TrimRight(scanner.Text(), "\r")
	write := func(format string, args ...any) { _, _ = fmt.Fprintf(c, format+"\n", args...) }
	switch {
	case line == "ACCOUNT":
		email, name := s.accountFromIPATool()
		if email == "" {
			write("error needlogin")
			return
		}
		if name != "" {
			write("name %s", oneLine(name))
		}
		write("done %s", oneLine(email))
	case strings.HasPrefix(line, "LOGIN "):
		raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(line[6:]))
		if err != nil {
			write("error Bad sign-in request")
			return
		}
		parts := strings.Split(string(raw), "\n")
		email, password, code := "", "", ""
		if len(parts) > 0 {
			email = strings.TrimSpace(parts[0])
		}
		if len(parts) > 1 {
			password = strings.TrimRight(parts[1], "\r")
		}
		if len(parts) > 2 {
			code = strings.TrimSpace(parts[2])
		}
		if email == "" || password == "" {
			write("error Both the Apple ID and its password are needed")
			return
		}
		args := []string{"auth", "login", "--email", email, "--password-stdin", "--non-interactive", "--format", "json"}
		if code != "" {
			args = append(args, "--auth-code", code)
		}
		out, loginErr := s.command(180*time.Second, password+"\n", s.cfg.ipatool, args...)
		lower := strings.ToLower(out)
		asksCode := strings.Contains(lower, "2fa code is required") || strings.Contains(lower, "auth-code")
		if loginErr == nil && !asksCode {
			s.mu.Lock()
			s.loggedIn = true
			s.mu.Unlock()
			write("done %s", oneLine(email))
			return
		}
		out = strings.ReplaceAll(out, password, "***")
		if asksCode && code == "" {
			write("need2fa")
			return
		}
		if strings.TrimSpace(out) == "" {
			out = loginErr.Error()
		}
		write("error %s", oneLine(out))
	case strings.HasPrefix(line, "GET "):
		fields := strings.Fields(line)
		if len(fields) < 2 || !bundleID.MatchString(fields[1]) {
			write("error Bad bundle identifier")
			return
		}
		s.installerGet(c, fields[1])
	case strings.HasPrefix(line, "INSTALL "):
		path := strings.TrimSpace(line[8:])
		if path == "" {
			write("error Bad INSTALL request")
			return
		}
		write("progress 10 Installing")
		if out, err := s.command(10*time.Minute, "", s.cfg.appinst, path); err != nil {
			write("error %s", oneLine(err.Error()+" "+out))
			return
		}
		write("done")
	default:
		write("error Unknown request")
	}
}

func (s *store) installerGet(c net.Conn, bid string) {
	write := func(format string, args ...any) { _, _ = fmt.Fprintf(c, format+"\n", args...) }
	if email, _ := s.accountFromIPATool(); email == "" {
		write("error needlogin")
		return
	}
	work := filepath.Join(s.cfg.root, "work", bid)
	_ = os.RemoveAll(work)
	if err := os.MkdirAll(work, 0o700); err != nil {
		write("error %s", oneLine(err.Error()))
		return
	}
	enc := filepath.Join(work, "encrypted.ipa")
	dec := filepath.Join(work, "decrypted.ipa")
	write("progress 1 Downloading")
	out, err := s.command(20*time.Minute, "", s.cfg.ipatool, "download", "--bundle-identifier", bid,
		"--platform", "ipad", "--purchase", "--non-interactive", "--format", "json", "--output", enc)
	if err != nil {
		if looksNotSignedIn(out) {
			write("error needlogin")
		} else {
			write("error %s", oneLine(out))
		}
		return
	}
	if info, err := os.Stat(enc); err != nil || info.Size() == 0 {
		write("error ipatool produced no IPA")
		return
	}
	write("progress 57 Setting up decryption")
	entries, err := os.ReadDir(s.cfg.model)
	if err != nil {
		write("error %s", oneLine(err.Error()))
		return
	}
	if len(entries) == 0 {
		if out, err = s.command(10*time.Minute, "", s.cfg.unfairplay, "setup", "--enrollment",
			s.cfg.enrollment, "--ipa", enc, "--model-dir", s.cfg.model); err != nil {
			write("error unfairplay setup: %s", oneLine(out))
			return
		}
	}
	write("progress 60 Decrypting")
	report := filepath.Join(work, "unfairplay-report.json")
	if out, err = s.command(10*time.Minute, "", s.cfg.unfairplay, "decrypt", "--input", enc,
		"--output", dec, "--report", report, "--model", s.cfg.model, "--force"); err != nil {
		write("error unfairplay decrypt: %s", oneLine(out))
		return
	}
	if info, err := os.Stat(dec); err != nil || info.Size() == 0 {
		write("error unfairplay produced no decrypted IPA")
		return
	}
	write("progress 75 Installing")
	// unixnu-appinst also accepts the bundle id as the first argument; it
	// then passes CFBundleIdentifier to LSApplicationWorkspace in options.
	if out, err = s.command(10*time.Minute, "", s.cfg.appinst, bid, dec); err != nil {
		write("error install: %s", oneLine(out))
		return
	}
	_ = os.Remove(enc)
	_ = os.Remove(dec)
	write("done %s", bid)
}

func (s *store) serveInstaller() {
	socket := s.cfg.socket
	_ = os.Remove(socket)
	if err := os.MkdirAll(filepath.Dir(socket), 0o755); err != nil {
		log.Printf("wujistored: installer socket dir: %v", err)
		return
	}
	listener, err := net.Listen("unix", socket)
	if err != nil {
		log.Printf("wujistored: installer socket: %v", err)
		return
	}
	_ = os.Chmod(socket, 0o666)
	log.Printf("wujistored installer socket %s", socket)
	for {
		conn, err := listener.Accept()
		if err != nil {
			log.Printf("wujistored: installer accept: %v", err)
			return
		}
		go s.installerConn(conn)
	}
}

// The standalone WujiStore app is sandboxed and may not connect to the
// LaunchDaemon's Unix socket under /var/run. Its installer protocol is
// identical over loopback TCP, which its network-outbound allowance permits.
func (s *store) serveInstallerTCP() {
	addr := envOr("WUJI_STORE_IPC_ADDR", "127.0.0.1:8098")
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		log.Printf("wujistored: installer TCP socket: %v", err)
		return
	}
	log.Printf("wujistored installer TCP %s", addr)
	for {
		conn, err := listener.Accept()
		if err != nil {
			log.Printf("wujistored: installer TCP accept: %v", err)
			return
		}
		go s.installerConn(conn)
	}
}

func writeJSON(w http.ResponseWriter, code int, value any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(value)
}

func (s *store) apiLogin(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, loginResponse{Message: "POST only"})
		return
	}
	var req loginRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); err != nil {
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: "bad JSON"})
		return
	}
	req.Email = strings.TrimSpace(req.Email)
	req.Code = strings.TrimSpace(req.Code)
	if req.Email == "" || req.Password == "" {
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: "Apple ID and password are required"})
		return
	}
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		writeJSON(w, http.StatusConflict, loginResponse{Message: "another operation is in progress"})
		return
	}
	s.busy, s.step, s.message = true, "login", "Signing in with Apple ID..."
	s.mu.Unlock()

	args := []string{"--non-interactive", "auth", "login", "--email", req.Email, "--password-stdin"}
	if req.Code != "" {
		args = append(args, "--auth-code", req.Code)
	}
	out, err := s.command(180*time.Second, req.Password+"\n", s.cfg.ipatool, args...)
	lower := strings.ToLower(out)
	need2fa := err != nil && (strings.Contains(lower, "2fa code is required") || strings.Contains(lower, "--auth-code"))
	if err == nil {
		_, _ = s.command(30*time.Second, "", s.cfg.ipatool, "--non-interactive", "auth", "info")
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	s.busy = false
	s.step = ""
	s.message = out
	if len(s.message) > maxOutput {
		s.message = s.message[len(s.message)-maxOutput:]
	}
	if need2fa {
		s.loggedIn = false
		s.message = "2FA code required. Enter the code and submit again (the password is still needed)."
		writeJSON(w, http.StatusOK, loginResponse{OK: false, Need2FA: true, Message: s.message})
		return
	}
	if err != nil {
		s.loggedIn = false
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: s.message})
		return
	}
	s.loggedIn = true
	s.message = "Signed in. You can download and install an app now."
	s.logLocked("login: ok")
	writeJSON(w, http.StatusOK, loginResponse{OK: true, Message: s.message})
}

func (s *store) apiInstall(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, loginResponse{Message: "POST only"})
		return
	}
	var input struct {
		BundleID string `json:"bundle_id"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&input); err != nil {
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: "bad JSON"})
		return
	}
	input.BundleID = strings.TrimSpace(input.BundleID)
	if !bundleID.MatchString(input.BundleID) {
		writeJSON(w, http.StatusBadRequest, loginResponse{Message: "invalid bundle identifier"})
		return
	}
	s.mu.Lock()
	if s.busy {
		s.mu.Unlock()
		writeJSON(w, http.StatusConflict, loginResponse{Message: "another operation is in progress"})
		return
	}
	s.busy, s.step, s.message = true, "download", "Starting..."
	s.logs = nil
	s.logLocked("bundle: " + input.BundleID)
	s.mu.Unlock()
	go s.install(input.BundleID)
	writeJSON(w, http.StatusAccepted, loginResponse{OK: true, Message: "started"})
}

func (s *store) fail(err error, step string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.busy = false
	s.step = "error"
	s.message = step + ": " + err.Error()
	s.logLocked(s.message)
}

func (s *store) install(bid string) {
	work := filepath.Join(s.cfg.root, "work", bid)
	if err := os.RemoveAll(work); err != nil {
		s.fail(err, "prepare work dir")
		return
	}
	if err := os.MkdirAll(work, 0o700); err != nil {
		s.fail(err, "prepare work dir")
		return
	}
	enc := filepath.Join(work, "encrypted.ipa")
	dec := filepath.Join(work, "decrypted.ipa")

	s.mu.Lock()
	s.step, s.message = "download", "Downloading from the App Store..."
	s.mu.Unlock()
	args := []string{"--non-interactive", "--format", "json", "download", "--bundle-identifier", bid,
		"--platform", "ipad", "--purchase", "--output", enc}
	out, err := s.command(20*time.Minute, "", s.cfg.ipatool, args...)
	if err != nil {
		s.mu.Lock()
		s.logLocked(out)
		s.mu.Unlock()
		s.fail(err, "download")
		return
	}
	if info, err := os.Stat(enc); err != nil || info.Size() == 0 {
		s.fail(fmt.Errorf("ipatool produced no IPA"), "download")
		return
	}

	s.mu.Lock()
	s.step, s.message = "setup", "Preparing decryption model..."
	s.mu.Unlock()
	entries, err := os.ReadDir(s.cfg.model)
	if err != nil {
		s.fail(err, "model")
		return
	}
	if len(entries) == 0 {
		if _, err = s.command(10*time.Minute, "", s.cfg.unfairplay, "setup",
			"--enrollment", s.cfg.enrollment, "--ipa", enc, "--model-dir", s.cfg.model); err != nil {
			s.fail(err, "unfairplay setup")
			return
		}
	}

	s.mu.Lock()
	s.step, s.message = "decrypt", "Decrypting the downloaded app..."
	s.mu.Unlock()
	report := filepath.Join(work, "unfairplay-report.json")
	if _, err = s.command(10*time.Minute, "", s.cfg.unfairplay, "decrypt",
		"--input", enc, "--output", dec, "--report", report, "--model", s.cfg.model, "--force"); err != nil {
		s.fail(err, "unfairplay decrypt")
		return
	}
	if info, err := os.Stat(dec); err != nil || info.Size() == 0 {
		s.fail(fmt.Errorf("unfairplay produced no decrypted IPA"), "decrypt")
		return
	}

	s.mu.Lock()
	s.step, s.message = "install", "Installing with AppSync..."
	s.mu.Unlock()
	if out, err = s.command(10*time.Minute, "", s.cfg.appinst, dec); err != nil {
		s.mu.Lock()
		s.logLocked(out)
		s.mu.Unlock()
		s.fail(err, "install")
		return
	}

	_ = os.Remove(enc)
	_ = os.Remove(dec)
	s.mu.Lock()
	s.busy = false
	s.step = "done"
	s.message = "Installed " + bid
	s.logLocked("installed: " + bid)
	s.mu.Unlock()
}

const page = `<!doctype html>
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="color-scheme" content="dark">
<title>Wuji Store</title>
<style>
body{font:16px -apple-system,BlinkMacSystemFont,sans-serif;margin:0;background:#111;color:#eee}
main{max-width:720px;margin:0 auto;padding:24px 18px 80px}
h1{font-size:26px;margin:0 0 4px}p.sub{color:#aaa;margin:0 0 22px}
section{background:#1d1d1f;border:1px solid #333;border-radius:14px;padding:16px;margin:16px 0}
h2{font-size:18px;margin:0 0 12px}label{display:block;font-size:13px;color:#bbb;margin:10px 0 4px}
input{box-sizing:border-box;width:100%;padding:11px;border-radius:8px;border:1px solid #555;background:#0b0b0c;color:#fff;font-size:16px}
button{margin-top:14px;width:100%;padding:12px;border-radius:10px;border:0;background:#0a84ff;color:#fff;font-size:16px;font-weight:600}
button:disabled{opacity:.45}#msg{white-space:pre-wrap;color:#bbb;min-height:1.3em;margin-top:12px}
#log{white-space:pre-wrap;font:12px ui-monospace,Menlo,monospace;color:#aaa;background:#0b0b0c;
border-radius:8px;padding:10px;margin-top:12px;max-height:280px;overflow:auto}
code{color:#8fd3ff}small{color:#888;display:block;margin-top:8px}
</style>
<main>
<h1>Wuji Store</h1>
<p class="sub">在平板上登录 Apple ID，下载并安装 App Store 应用。</p>
<section>
<h2>1. Apple ID 登录（ipatool）</h2>
<form id="login">
<label for="email">Apple ID（邮箱或手机号）</label><input id="email" type="text" autocomplete="username" autocapitalize="none" autocorrect="off" required>
<label for="password">密码</label><input id="password" type="password" autocomplete="current-password" required>
<label for="code">2FA 验证码（提示需要时填写）</label><input id="code" type="text" inputmode="numeric" autocomplete="one-time-code">
<button id="loginBtn" type="submit">登录 / 提交验证码</button>
</form>
<div id="loginMsg"></div>
<small>密码只通过标准输入传给 ipatool，不会写入日志；登录状态保存在设备的 keychain。</small>
</section>
<section>
<h2>2. 下载并安装 App</h2>
<form id="install">
<label for="bundle">Bundle ID（例如 com.example.app）</label><input id="bundle" type="text" autocapitalize="none" autocorrect="off" required>
<button id="installBtn" type="submit">下载并安装</button>
</form>
<div id="msg"></div>
<pre id="log"></pre>
<small>只能下载免费或当前账号已购买的应用。流程由本机 ipatool → unfairplay → AppSync 完成。</small>
</section>
</main>
<script>
const $=id=>document.getElementById(id);
const loginForm=$('login'), installForm=$('install'), loginMsg=$('loginMsg'), msg=$('msg'), log=$('log');
async function api(path, body){
  const r=await fetch(path,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
  let j={}; try{j=await r.json()}catch(e){}
  if(!r.ok && !j.message){j.message=await r.text()}
  return j;
}
loginForm.addEventListener('submit',async e=>{
  e.preventDefault(); $('loginBtn').disabled=true;
  try {
    const j=await api('/api/login',{email:$('email').value,password:$('password').value,code:$('code').value});
    loginMsg.textContent=j.message||'';
    if(j.ok){$('password').value='';$('code').value='';}
    if(j.need_2fa){$('code').focus();}
  } finally { $('loginBtn').disabled=false; }
});
installForm.addEventListener('submit',async e=>{
  e.preventDefault(); $('installBtn').disabled=true;
  try {
    const j=await api('/api/install',{bundle_id:$('bundle').value.trim()});
    msg.textContent=j.message||'';
    if(j.ok){ poll(); } else { $('installBtn').disabled=false; }
  } catch(err){ msg.textContent=String(err); $('installBtn').disabled=false; }
});
let timer=null;
async function poll(){
  if(timer) clearTimeout(timer);
  try{
    const r=await fetch('/api/status',{cache:'no-store'}); const j=await r.json();
    msg.textContent=j.message||j.step||'';
    log.textContent=(j.logs||[]).join('\n');
    if(j.busy){ timer=setTimeout(poll,1000); }
    else { $('installBtn').disabled=false; }
  }catch(e){ timer=setTimeout(poll,2000); }
}
$('code').addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();loginForm.requestSubmit();}});
poll();
</script>`

func (s *store) index(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_, _ = io.WriteString(w, page)
}

func main() {
	log.SetFlags(log.LstdFlags | log.Lmicroseconds)
	cfg := loadConfig()
	s := &store{cfg: cfg}
	if err := preparePrivateState(cfg); err != nil {
		log.Printf("wujistored: %v", err)
		s.step, s.message = "error", "startup: "+err.Error()
	}
	if _, err := s.command(20*time.Second, "", cfg.ipatool, "--non-interactive", "auth", "info"); err == nil {
		s.loggedIn = true
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/", s.index)
	mux.HandleFunc("/api/login", s.apiLogin)
	mux.HandleFunc("/api/install", s.apiInstall)
	mux.HandleFunc("/api/status", s.apiStatus)
	mux.HandleFunc("/api/storefront", s.apiStorefront)
	mux.HandleFunc("/api/open", s.apiOpen)
	addr := envOr("WUJI_STORE_ADDR", "127.0.0.1:8099")
	log.Printf("wujistored listening on %s", addr)
	go s.serveInstaller()
	go s.serveInstallerTCP()
	server := &http.Server{Addr: addr, Handler: mux, ReadHeaderTimeout: 10 * time.Second}
	if err := server.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}
