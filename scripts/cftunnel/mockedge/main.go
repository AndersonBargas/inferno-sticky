// mockedge: a stand-in for the Cloudflare edge, to test cftunnel.
// It accepts the tunnel connection (plain TCP, TLS 1.3 with -tls, or QUIC
// with -quic), plays the edge's side of the HTTP/2 or QUIC protocol, serves
// RegistrationServer on the control stream with cloudflared's own Cap'n
// Proto code, then sends test requests and reports PASS/FAIL per test.
//
// It builds inside a cloudflared checkout, which provides tunnelrpc and the
// module's dependencies; scripts/cftunnel/test.sh does that.
package main

import (
	"bufio"
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/pem"
	"flag"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"io"
	"log"
	"math/big"
	"net"
	"net/http"
	"os"
	"strings"
	"time"

	"github.com/google/uuid"
	"golang.org/x/net/http2"

	"github.com/quic-go/quic-go"

	"github.com/cloudflare/cloudflared/tunnelrpc"
	"github.com/cloudflare/cloudflared/tunnelrpc/pogs"
	rpcquic "github.com/cloudflare/cloudflared/tunnelrpc/quic"
)

type reg struct{ done chan struct{} }

func (r *reg) RegisterConnection(ctx context.Context, auth pogs.TunnelAuth, id uuid.UUID, idx byte, o *pogs.ConnectionOptions) (*pogs.ConnectionDetails, error) {
	log.Printf("RegisterConnection: account=%s secret=%x tunnel=%s conn=%d client=%x version=%q arch=%q features=%v attempts=%d",
		auth.AccountTag, auth.TunnelSecret, id, idx, o.Client.ClientID, o.Client.Version, o.Client.Arch, o.Client.Features, o.NumPreviousAttempts)
	close(r.done)
	return &pogs.ConnectionDetails{UUID: uuid.New(), Location: "MOCK", TunnelIsRemotelyManaged: true}, nil
}
func (r *reg) UnregisterConnection(ctx context.Context) { log.Printf("UnregisterConnection") }
func (r *reg) UpdateLocalConfiguration(ctx context.Context, c []byte) error {
	log.Printf("UpdateLocalConfiguration %s", c)
	return nil
}

type rwc struct {
	io.Reader
	io.WriteCloser
}

var (
	listen  = flag.String("l", "127.0.0.1:7844", "listen")
	tests   = flag.String("t", "hello,cfg,http,ws,tcp", "tests")
	host    = flag.String("host", "sticky.example.com", "hostname in the requests")
	wsdest  = flag.String("tcp", "127.0.0.1:5641", "warp tcp destination")
	ntok    = flag.Bool("token", false, "print a test token and exit")
	usetls  = flag.Bool("tls", false, "TLS 1.3 (h2.cftunnel.com); the root goes to -ca")
	useq    = flag.Bool("quic", false, "QUIC on UDP (quic.cftunnel.com)")
	cafile  = flag.String("ca", "/tmp/mockca.pem", "where to write the test root")
	shellpw = flag.String("shellpass", "test-password-123", "the password for the shell test")
	quick   = flag.String("quick", "", "also serve the quick-tunnel API (POST /tunnel, as api.trycloudflare.com) over TLS on this address")
)

func mkcerts() *tls.Config {
	// the root persists (key beside the PEM) so a test image can carry it
	var cakey *ecdsa.PrivateKey
	var cader []byte
	if kb, err := os.ReadFile(*cafile + ".key"); err == nil {
		blk, _ := pem.Decode(kb)
		cakey, _ = x509.ParseECPrivateKey(blk.Bytes)
		cb, _ := os.ReadFile(*cafile)
		blk, _ = pem.Decode(cb)
		cader = blk.Bytes
	} else {
		cakey, _ = ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		ca := &x509.Certificate{SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: "mock edge root"},
			NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(365 * 24 * time.Hour), IsCA: true,
			BasicConstraintsValid: true, KeyUsage: x509.KeyUsageCertSign}
		cader, _ = x509.CreateCertificate(rand.Reader, ca, ca, &cakey.PublicKey, cakey)
		kd, _ := x509.MarshalECPrivateKey(cakey)
		os.WriteFile(*cafile+".key", pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: kd}), 0600)
	}
	ca, _ := x509.ParseCertificate(cader)
	// an intermediate on P-384, as real chains often have
	ikey, _ := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	it := &x509.Certificate{SerialNumber: big.NewInt(2), Subject: pkix.Name{CommonName: "mock edge intermediate"},
		NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(24 * time.Hour), IsCA: true,
		BasicConstraintsValid: true, KeyUsage: x509.KeyUsageCertSign}
	ider, _ := x509.CreateCertificate(rand.Reader, it, ca, &ikey.PublicKey, cakey)
	it, _ = x509.ParseCertificate(ider)
	lkey, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	leaf := &x509.Certificate{SerialNumber: big.NewInt(3), Subject: pkix.Name{CommonName: "cftunnel.com"},
		DNSNames: []string{"h2.cftunnel.com", "quic.cftunnel.com", "api.trycloudflare.com"}, SignatureAlgorithm: x509.ECDSAWithSHA384,
		NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(24 * time.Hour)}
	lder, err := x509.CreateCertificate(rand.Reader, leaf, it, &lkey.PublicKey, ikey)
	if err != nil {
		log.Fatal(err)
	}
	os.WriteFile(*cafile, pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: cader}), 0644)
	return &tls.Config{
		Certificates:     []tls.Certificate{{Certificate: [][]byte{lder, ider}, PrivateKey: lkey}},
		MinVersion:       tls.VersionTLS13,
		CurvePreferences: []tls.CurveID{tls.X25519MLKEM768, tls.CurveP256}, // as the edge: no plain X25519
	}
}

func main() {
	flag.Parse()
	if *ntok {
		s := make([]byte, 32)
		rand.Read(s)
		j := fmt.Sprintf(`{"a":"0123456789abcdef0123456789abcdef","t":"%s","s":"%s"}`, uuid.New(), base64.StdEncoding.EncodeToString(s))
		fmt.Println(base64.StdEncoding.EncodeToString([]byte(j)))
		return
	}
	var tc *tls.Config
	if *usetls || *useq || *quick != "" {
		tc = mkcerts()
	}
	if *quick != "" {
		go quickapi(tc.Clone())
	}
	if *useq {
		tc.NextProtos = []string{"argotunnel"}
		ln, err := quic.ListenAddr(*listen, tc, &quic.Config{MaxIdleTimeout: 30 * time.Second, KeepAlivePeriod: 5 * time.Second})
		if err != nil {
			log.Fatal(err)
		}
		log.Printf("mockedge listening on udp %s (quic)", *listen)
		for {
			c, err := ln.Accept(context.Background())
			if err != nil {
				log.Fatal(err)
			}
			go qconn(c)
		}
	}
	ln, err := net.Listen("tcp", *listen)
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("mockedge listening on %s (tls %v)", *listen, *usetls)
	for {
		c, err := ln.Accept()
		if err != nil {
			log.Fatal(err)
		}
		if tc != nil {
			tlsc := tls.Server(c, tc)
			if err := tlsc.Handshake(); err != nil {
				log.Printf("tls handshake: %v", err)
				continue
			}
			log.Printf("tls: %x suite %x", tlsc.ConnectionState().Version, tlsc.ConnectionState().CipherSuite)
			c = tlsc
		}
		go conn(c)
	}
}

func conn(c net.Conn) {
	log.Printf("connection from %s", c.RemoteAddr())
	tr := &http2.Transport{AllowHTTP: true}
	cc, err := tr.NewClientConn(c)
	if err != nil {
		log.Printf("h2: %v", err)
		return
	}
	pr, pw := io.Pipe()
	req, _ := http.NewRequest("GET", "http://localhost/", pr)
	req.Header.Set("Cf-Cloudflared-Proxy-Connection-Upgrade", "control-stream")
	resp, err := cc.RoundTrip(req)
	if err != nil {
		log.Printf("control stream: %v", err)
		return
	}
	log.Printf("control stream: %s", resp.Status)
	r := &reg{done: make(chan struct{})}
	srv := tunnelrpc.NewRegistrationServer(r)
	go func() {
		err := srv.Serve(context.Background(), rwc{resp.Body, pw})
		log.Printf("rpc serve ended: %v", err)
	}()
	select {
	case <-r.done:
	case <-time.After(60 * time.Second):
		log.Printf("no registration")
		return
	}
	time.Sleep(500 * time.Millisecond)
	for _, t := range strings.Split(*tests, ",") {
		start := time.Now()
		err := run(cc, t)
		log.Printf("TEST %s: %v (%v)", t, errs(err), time.Since(start))
	}
	log.Printf("tests done")
}

func errs(e error) string {
	if e == nil {
		return "PASS"
	}
	return "FAIL " + e.Error()
}

func run(cc *http2.ClientConn, t string) error {
	switch t {
	case "hello":
		req, _ := http.NewRequest("GET", "http://"+*host+"/", nil)
		resp, err := cc.RoundTrip(req)
		if err != nil {
			return err
		}
		b, _ := io.ReadAll(resp.Body)
		log.Printf("hello: %s %v %q", resp.Status, resp.Header, b)
		if !strings.Contains(string(b), "Hello from Inferno") {
			return fmt.Errorf("unexpected body")
		}
		return nil
	case "cfg":
		cfg := `{"version":3,"config":{"ingress":[{"hostname":"` + *host + `","path":"/x","service":"http_status:418"},{"hostname":"ssh.example.com","service":"tcp://127.0.0.1:2222"},{"hostname":"web.example.com","service":"http://10.0.2.2:8080"},{"service":"hello_world"}]}}`
		req, _ := http.NewRequest("PUT", "http://localhost/", strings.NewReader(cfg))
		req.Header.Set("Cf-Cloudflared-Proxy-Connection-Upgrade", "update-configuration")
		resp, err := cc.RoundTrip(req)
		if err != nil {
			return err
		}
		b, _ := io.ReadAll(resp.Body)
		log.Printf("cfg: %s %q", resp.Status, b)
		req, _ = http.NewRequest("GET", "http://"+*host+"/x/y", nil)
		resp, err = cc.RoundTrip(req)
		if err != nil {
			return err
		}
		io.Copy(io.Discard, resp.Body)
		if resp.StatusCode != 418 {
			return fmt.Errorf("status %d after config", resp.StatusCode)
		}
		return nil
	case "http":
		// web.example.com -> http://10.0.2.2:8080 (a server on this host)
		body := strings.Repeat("0123456789", 20000)
		req, _ := http.NewRequest("POST", "http://web.example.com/echo?a=1", strings.NewReader(body))
		req.ContentLength = int64(len(body))
		req.Header.Set("X-Test", "yes")
		resp, err := cc.RoundTrip(req)
		if err != nil {
			return err
		}
		b, _ := io.ReadAll(resp.Body)
		uh := resp.Header.Get("Cf-Cloudflared-Response-Headers")
		log.Printf("http: %s len=%d userheaders=%s", resp.Status, len(b), decodeHeaders(uh))
		if string(b) != body {
			return fmt.Errorf("echo mismatch (%d bytes)", len(b))
		}
		return nil
	case "ws":
		// ssh.example.com -> tcp://127.0.0.1:2222 : websocket bridge
		pr, pw := io.Pipe()
		req, _ := http.NewRequest("GET", "http://ssh.example.com/", pr)
		req.Header.Set("Cf-Cloudflared-Proxy-Connection-Upgrade", "websocket")
		req.Header.Set("Sec-Websocket-Key", "dGhlIHNhbXBsZSBub25jZQ==")
		req.Header.Set("Sec-Websocket-Version", "13")
		resp, err := cc.RoundTrip(req)
		if err != nil {
			return err
		}
		uh := decodeHeaders(resp.Header.Get("Cf-Cloudflared-Response-Headers"))
		log.Printf("ws: %s %s", resp.Status, uh)
		if !strings.Contains(uh, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") {
			return fmt.Errorf("bad accept key")
		}
		// the origin is the Sticky's echo service: send a masked frame, expect it back
		msg := []byte("hello websocket through the tunnel")
		pw.Write(wsmask(2, msg))
		br := bufio.NewReader(resp.Body)
		got, err := wsread(br)
		if err != nil {
			return err
		}
		pw.Close()
		if string(got) != string(msg) {
			return fmt.Errorf("ws echo: %q", got)
		}
		return nil
	case "tcp":
		pr, pw := io.Pipe()
		req, _ := http.NewRequest("CONNECT", "http://"+*wsdest+"/", pr)
		req.Host = *wsdest
		req.Header.Set("Cf-Cloudflared-Proxy-Src", "198.51.100.1")
		resp, err := cc.RoundTrip(req)
		if err != nil {
			return err
		}
		log.Printf("tcp: %s", resp.Status)
		go pw.Write([]byte("ping over warp\n"))
		b := make([]byte, 100)
		n, err := resp.Body.Read(b)
		pw.Close()
		if err != nil && n == 0 {
			return err
		}
		if string(b[:n]) != "ping over warp\n" {
			return fmt.Errorf("tcp echo: %q", b[:n])
		}
		return nil
	}
	return fmt.Errorf("unknown test")
}

func decodeHeaders(s string) string {
	var out []string
	for _, p := range strings.Split(s, ";") {
		kv := strings.Split(p, ":")
		if len(kv) != 2 {
			continue
		}
		k, _ := base64.RawStdEncoding.DecodeString(kv[0])
		v, _ := base64.RawStdEncoding.DecodeString(kv[1])
		out = append(out, string(k)+"="+string(v))
	}
	return strings.Join(out, " ")
}

func wsmask(op byte, p []byte) []byte {
	m := []byte{1, 2, 3, 4}
	f := []byte{0x80 | op, 0x80 | byte(len(p))}
	f = append(f, m...)
	for i, b := range p {
		f = append(f, b^m[i%4])
	}
	return f
}

func wsread(r *bufio.Reader) ([]byte, error) {
	h := make([]byte, 2)
	if _, err := io.ReadFull(r, h); err != nil {
		return nil, err
	}
	n := int(h[1] & 0x7f)
	if n == 126 {
		e := make([]byte, 2)
		io.ReadFull(r, e)
		n = int(e[0])<<8 | int(e[1])
	}
	p := make([]byte, n)
	_, err := io.ReadFull(r, p)
	return p, err
}

func qconn(c *quic.Conn) {
	log.Printf("quic connection from %s", c.RemoteAddr())
	ctl, err := c.AcceptStream(context.Background())
	if err != nil {
		log.Printf("accept control stream: %v", err)
		return
	}
	r := &reg{done: make(chan struct{})}
	srv := tunnelrpc.NewRegistrationServer(r)
	go func() {
		err := srv.Serve(context.Background(), ctl)
		log.Printf("rpc serve ended: %v", err)
	}()
	select {
	case <-r.done:
	case <-time.After(60 * time.Second):
		log.Printf("no registration")
		return
	}
	time.Sleep(300 * time.Millisecond)
	for _, t := range strings.Split(*tests, ",") {
		start := time.Now()
		err := qrun(c, t)
		log.Printf("TEST %s: %v (%v)", t, errs(err), time.Since(start))
	}
	log.Printf("tests done")
}

func qreq(c *quic.Conn, dest string, typ pogs.ConnectionType, md ...pogs.Metadata) (*quic.Stream, *pogs.ConnectResponse, error) {
	return qreqb(c, nil, dest, typ, md...)
}

// qreqb sends body while waiting for the response, as the edge does
func qreqb(c *quic.Conn, body []byte, dest string, typ pogs.ConnectionType, md ...pogs.Metadata) (*quic.Stream, *pogs.ConnectResponse, error) {
	s, err := c.OpenStreamSync(context.Background())
	if err != nil {
		return nil, nil, err
	}
	rcs := rpcquic.RequestClientStream{ReadWriteCloser: s}
	if err := rcs.WriteConnectRequestData(dest, typ, md...); err != nil {
		return nil, nil, err
	}
	if body != nil {
		go func() { s.Write(body); s.Close() }()
	}
	resp, err := rcs.ReadConnectResponseData()
	return s, resp, err
}

func meta(r *pogs.ConnectResponse, k string) string {
	for _, m := range r.Metadata {
		if m.Key == k {
			return m.Val
		}
	}
	return ""
}

func qrun(c *quic.Conn, t string) error {
	switch t {
	case "wm":
		// inferno_wm: the page, then the screen in strips over the
		// WebSocket; a tap on the start menu must change the screen
		s, r, err := qreq(c, "https://"+*host+"/", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host})
		if err != nil {
			return err
		}
		s.Close()
		page, _ := io.ReadAll(s)
		if meta(r, "HttpStatus") != "200" || !strings.Contains(string(page), "<canvas") {
			return fmt.Errorf("page: status %s, %d bytes", meta(r, "HttpStatus"), len(page))
		}
		s, r, err = qreq(c, "https://"+*host+"/ws", pogs.ConnectionTypeWebsocket,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host},
			pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Key", Val: "dGhlIHNhbXBsZSBub25jZQ=="},
			pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Version", Val: "13"})
		if err != nil {
			return err
		}
		defer s.Close()
		br := bufio.NewReader(s)
		var img *image.Gray
		w, h := 0, 0
		// read frames for d; the number of strips that came
		collect := func(d time.Duration) int {
			n := 0
			deadline := time.Now().Add(d)
			for time.Now().Before(deadline) {
				s.SetReadDeadline(deadline)
				got, err := wsread(br)
				if err != nil {
					break
				}
				if len(got) > 5 && string(got[:5]) == "size " {
					fmt.Sscanf(string(got), "size %d %d", &w, &h)
					img = image.NewGray(image.Rect(0, 0, w, h))
					continue
				}
				if len(got) < 6 || got[0] != 'S' || img == nil {
					continue
				}
				y, rows, sw := int(got[1])<<8|int(got[2]), int(got[3]), int(got[4])<<8|int(got[5])
				o := 0
				for i := 6; i+1 < len(got); i += 2 {
					for k := 0; k < int(got[i]) && o < sw*rows; k++ {
						img.SetGray(o%sw, y+o/sw, color.Gray{got[i+1]})
						o++
					}
				}
				if o != sw*rows {
					log.Printf("wm: strip at %d: %d of %d pixels", y, o, sw*rows)
				}
				n++
			}
			return n
		}
		save := func(name string) {
			if f, err := os.Create(name); err == nil {
				png.Encode(f, img)
				f.Close()
			}
		}
		n1 := collect(6 * time.Second)
		if img == nil || w < 100 || h < 100 {
			return fmt.Errorf("no size (%d strips)", n1)
		}
		log.Printf("wm: %dx%d, %d strips at first", w, h, n1)
		if n1 < (h+15)/16 {
			return fmt.Errorf("first screen: %d strips of %d", n1, (h+15)/16)
		}
		save("/tmp/cftunnel-wm-1.png")
		// the start menu: the bottom-left corner
		s.Write(wsmask(1, []byte(fmt.Sprintf("m 15 %d 1\n", h-16))))
		time.Sleep(200 * time.Millisecond)
		s.Write(wsmask(1, []byte(fmt.Sprintf("m 15 %d 0\n", h-16))))
		n2 := collect(8 * time.Second)
		log.Printf("wm: %d strips after the tap", n2)
		save("/tmp/cftunnel-wm-2.png")
		if n2 < 3 {
			return fmt.Errorf("the tap changed nothing (%d strips)", n2)
		}
		return nil
	case "shell":
		// inferno_shell: the page, a wrong password, then a shell
		s, r, err := qreq(c, "https://"+*host+"/", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host})
		if err != nil {
			return err
		}
		s.Close()
		page, _ := io.ReadAll(s)
		if meta(r, "HttpStatus") != "200" || !strings.Contains(string(page), "Inferno shell") {
			return fmt.Errorf("page: status %s, %d bytes", meta(r, "HttpStatus"), len(page))
		}
		try := func(pw string, cmd string) (string, error) {
			s, r, err := qreq(c, "https://"+*host+"/ws", pogs.ConnectionTypeWebsocket,
				pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host},
				pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Key", Val: "dGhlIHNhbXBsZSBub25jZQ=="},
				pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Version", Val: "13"})
			if err != nil {
				return "", err
			}
			defer s.Close()
			if meta(r, "HttpStatus") != "101" && meta(r, "HttpStatus") != "200" {
				return "", fmt.Errorf("ws status %s", meta(r, "HttpStatus"))
			}
			s.Write(wsmask(1, []byte(pw+"\n")))
			br := bufio.NewReader(s)
			out := ""
			sent := false
			deadline := time.Now().Add(20 * time.Second)
			for time.Now().Before(deadline) {
				s.SetReadDeadline(deadline)
				got, err := wsread(br)
				if err != nil {
					return out, nil
				}
				out += string(got)
				if cmd != "" && !sent {
					s.Write(wsmask(1, []byte(cmd+"\n")))
					sent = true
				}
				if cmd != "" && strings.Contains(out, "hello-from-sh") {
					return out, nil
				}
			}
			return out, nil
		}
		out, err := try("not-the-password", "")
		log.Printf("shell, wrong password: %q", out)
		if err != nil || !strings.Contains(out, "wrong password") {
			return fmt.Errorf("wrong password accepted? %q %v", out, err)
		}
		out, err = try(*shellpw, "echo hello-from-sh")
		log.Printf("shell: %q", out)
		if err != nil || !strings.Contains(out, "hello-from-sh") {
			return fmt.Errorf("no shell: %q %v", out, err)
		}
		return nil
	case "hello":
		s, r, err := qreq(c, "http://"+*host+"/", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host})
		if err != nil {
			return err
		}
		s.Close()
		b, _ := io.ReadAll(s)
		log.Printf("hello: status %s err %q %v %q", meta(r, "HttpStatus"), r.Error, r.Metadata, b)
		if !strings.Contains(string(b), "Hello from Inferno") {
			return fmt.Errorf("unexpected body")
		}
		return nil
	case "cfg":
		s, err := c.OpenStreamSync(context.Background())
		if err != nil {
			return err
		}
		cl, err := rpcquic.NewCloudflaredClient(context.Background(), s, 10*time.Second)
		if err != nil {
			return err
		}
		cfg := `{"ingress":[{"hostname":"` + *host + `","path":"/x","service":"http_status:418"},{"hostname":"ssh.example.com","service":"tcp://127.0.0.1:2222"},{"hostname":"web.example.com","service":"http://10.0.2.2:8080"},{"service":"hello_world"}]}`
		resp, err := cl.UpdateConfiguration(context.Background(), 7, []byte(cfg))
		if err != nil {
			return err
		}
		log.Printf("cfg: %+v", resp)
		s2, r, err := qreq(c, "http://"+*host+"/x/y", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: *host})
		if err != nil {
			return err
		}
		s2.Close()
		io.ReadAll(s2)
		if meta(r, "HttpStatus") != "418" {
			return fmt.Errorf("status %s after config", meta(r, "HttpStatus"))
		}
		return nil
	case "http":
		body := strings.Repeat("0123456789", 20000)
		s, r, err := qreqb(c, []byte(body), "http://web.example.com/echo?a=1", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "POST"}, pogs.Metadata{Key: "HttpHost", Val: "web.example.com"},
			pogs.Metadata{Key: "HttpHeader:Content-Length", Val: fmt.Sprint(len(body))},
			pogs.Metadata{Key: "HttpHeader:X-Test", Val: "yes"})
		if err != nil {
			return err
		}
		b, _ := io.ReadAll(s)
		log.Printf("http: status %s len=%d %v", meta(r, "HttpStatus"), len(b), r.Metadata)
		if string(b) != body {
			return fmt.Errorf("echo mismatch (%d bytes)", len(b))
		}
		return nil
	case "ws":
		s, r, err := qreq(c, "http://ssh.example.com/", pogs.ConnectionTypeWebsocket,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: "ssh.example.com"},
			pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Key", Val: "dGhlIHNhbXBsZSBub25jZQ=="},
			pogs.Metadata{Key: "HttpHeader:Sec-Websocket-Version", Val: "13"})
		if err != nil {
			return err
		}
		log.Printf("ws: status %s %v", meta(r, "HttpStatus"), r.Metadata)
		msg := []byte("hello websocket through the quic tunnel")
		s.Write(wsmask(2, msg))
		got, err := wsread(bufio.NewReader(s))
		s.Close()
		if err != nil {
			return err
		}
		if string(got) != string(msg) {
			return fmt.Errorf("ws echo: %q", got)
		}
		return nil
	case "tcp":
		s, r, err := qreq(c, *wsdest, pogs.ConnectionTypeTCP)
		if err != nil {
			return err
		}
		log.Printf("tcp: err %q", r.Error)
		go s.Write([]byte("ping over warp\n"))
		b := make([]byte, 100)
		n, err := s.Read(b)
		s.Close()
		if n == 0 {
			return err
		}
		if string(b[:n]) != "ping over warp\n" {
			return fmt.Errorf("tcp echo: %q", b[:n])
		}
		return nil
	case "big":
		// 1 MB download through the tunnel from the host origin
		s, r, err := qreq(c, "http://web.example.com/big", pogs.ConnectionTypeHTTP,
			pogs.Metadata{Key: "HttpMethod", Val: "GET"}, pogs.Metadata{Key: "HttpHost", Val: "web.example.com"})
		if err != nil {
			return err
		}
		s.Close()
		b, _ := io.ReadAll(s)
		log.Printf("big: status %s len=%d", meta(r, "HttpStatus"), len(b))
		if len(b) != 1<<20 {
			return fmt.Errorf("got %d bytes", len(b))
		}
		return nil
	}
	return fmt.Errorf("unknown test")
}

// quickapi plays api.trycloudflare.com: POST /tunnel hands out
// credentials and a random hostname, in a chunked answer as the real
// service sends
func quickapi(tc *tls.Config) {
	mux := http.NewServeMux()
	mux.HandleFunc("/tunnel", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != "POST" {
			http.Error(w, "method", 405)
			return
		}
		sec := make([]byte, 32)
		rand.Read(sec)
		host := fmt.Sprintf("mock-%x.trycloudflare.com", sec[:4])
		j := fmt.Sprintf(`{"success":true,"result":{"id":"%s","name":"qt","hostname":"%s","account_tag":"fedcba9876543210fedcba9876543210","secret":"%s"},"errors":[]}`,
			uuid.New(), host, base64.StdEncoding.EncodeToString(sec))
		log.Printf("QUICK: %s from %s (ua %q)", host, r.RemoteAddr, r.UserAgent())
		w.Header().Set("Content-Type", "application/json")
		w.Write([]byte(j[:20]))
		w.(http.Flusher).Flush()
		w.Write([]byte(j[20:]))
	})
	srv := &http.Server{Addr: *quick, Handler: mux, TLSConfig: tc}
	tc.NextProtos = []string{"http/1.1"}
	log.Printf("quick-tunnel API on %s", *quick)
	log.Fatal(srv.ListenAndServeTLS("", ""))
}
