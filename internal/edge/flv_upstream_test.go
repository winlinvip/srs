// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
	"srsx/internal/rtmp"
)

type edgeTestBody struct {
	*bytes.Reader
	closed bool
}

func (v *edgeTestBody) Close() error {
	v.closed = true
	return nil
}

func edgeTestFLVBody(header []byte, tags ...*Message) *edgeTestBody {
	b := append([]byte{}, header...)
	for _, m := range tags {
		b = append(b, FLVTag(m)...)
	}
	return &edgeTestBody{Reader: bytes.NewReader(b)}
}

func edgeTestReadUpstream(t *testing.T, up upstream, want ...*Message) {
	t.Helper()
	for i, w := range want {
		m, err := up.Read(context.Background())
		if err != nil {
			t.Fatalf("read %v: %+v", i, err)
		}
		if m.Type != w.Type || m.Timestamp != w.Timestamp || !bytes.Equal(m.Payload, w.Payload) {
			t.Fatalf("message %v got %+v, want %+v", i, m, w)
		}
	}
}

// What the C++ origin sends for HTTP-FLV: the header, then the metadata, the
// sequence headers and the GOP as tags.
func TestEdgeFLVUpstream_ReadsTags(t *testing.T) {
	tags := []*Message{
		edgeTestMetadata(t, 0, "live"),
		edgeTestAudio(0, 0xaf, 0x00, 0x12, 0x10),
		edgeTestVideo(0, 0x17, 0x00, 0x00, 0x00, 0x00),
		edgeTestVideo(40, 0x17, 0x01, 0x00, 0x00, 0x00, 0x65),
		edgeTestAudio(23, 0xaf, 0x01, 0x21),
		// Past 24 bits, the timestamp needs the extension byte.
		edgeTestVideo(0x01020304, 0x27, 0x01, 0x00, 0x00, 0x00, 0x41),
	}
	body := edgeTestFLVBody(FLVHeader(true, true), tags...)
	up, err := newFLVUpstream(body)
	if err != nil {
		t.Fatalf("header: %+v", err)
	}

	edgeTestReadUpstream(t, up, tags...)
	if _, err := up.Read(context.Background()); err == nil {
		t.Fatal("read past the end succeeded")
	}

	up.Close()
	if !body.closed {
		t.Fatal("close left the origin response open")
	}
}

// The spec allows other tag types, such as encrypted media; the hub caches
// and serves only audio, video and script data.
func TestEdgeFLVUpstream_SkipsOtherTagTypes(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	body := edgeTestFLVBody(FLVHeader(true, true),
		&Message{Type: rtmp.MessageType(15), Timestamp: 10, Payload: []byte{1, 2, 3}}, video)
	up, err := newFLVUpstream(body)
	if err != nil {
		t.Fatalf("header: %+v", err)
	}
	edgeTestReadUpstream(t, up, video)
}

// The data offset of the header is its size, 9 in version 1, but a writer
// may send a longer header.
func TestEdgeFLVUpstream_LongerHeaderSkipped(t *testing.T) {
	header := []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 12, 0xaa, 0xbb, 0xcc, 0, 0, 0, 0}
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	up, err := newFLVUpstream(edgeTestFLVBody(header, video))
	if err != nil {
		t.Fatalf("header: %+v", err)
	}
	edgeTestReadUpstream(t, up, video)
}

func TestEdgeFLVUpstream_BadHeaderRefused(t *testing.T) {
	for _, c := range []struct {
		name   string
		header []byte
	}{
		{"not FLV, such as an HTML error page", []byte("<html><body>error</body></html>")},
		{"data offset below 9", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 8, 0, 0, 0, 0}},
		{"truncated header", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0}},
		{"no PreviousTagSize0", []byte{'F', 'L', 'V', 0x01, 0x05, 0, 0, 0, 9}},
		{"empty body", nil},
	} {
		if _, err := newFLVUpstream(edgeTestFLVBody(c.header)); err == nil {
			t.Errorf("%v: header accepted", c.name)
		}
	}
}

// An origin that dies in the middle of a tag.
func TestEdgeFLVUpstream_TruncatedTagIsError(t *testing.T) {
	audio := edgeTestAudio(23, 0xaf, 0x01, 0x21)
	video := FLVTag(edgeTestVideo(40, 0x17, 0x01, 0x00, 0x00, 0x00, 0x65))

	for _, c := range []struct {
		name string
		cut  int
	}{
		{"in the tag header", 5},
		{"in the tag data", 13},
		{"in the PreviousTagSize", len(video) - 2},
	} {
		b := append(FLVHeader(true, true), FLVTag(audio)...)
		b = append(b, video[:c.cut]...)
		up, err := newFLVUpstream(&edgeTestBody{Reader: bytes.NewReader(b)})
		if err != nil {
			t.Fatalf("%v: header: %+v", c.name, err)
		}
		edgeTestReadUpstream(t, up, audio)
		if _, err := up.Read(context.Background()); err == nil {
			t.Fatalf("%v: truncated tag read", c.name)
		} else if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("%v: %+v, want unexpected EOF", c.name, err)
		}
	}
}

// A fake origin HTTP server that serves one FLV stream and records the request.
type edgeTestFLVOrigin struct {
	server *httptest.Server
	status int

	lock     sync.Mutex
	requests []*http.Request
}

func newEdgeTestFLVOrigin(t *testing.T, tls bool, tags ...*Message) *edgeTestFLVOrigin {
	t.Helper()
	v := &edgeTestFLVOrigin{status: http.StatusOK}
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		v.lock.Lock()
		v.requests = append(v.requests, r.Clone(context.Background()))
		status := v.status
		v.lock.Unlock()

		if status != http.StatusOK {
			http.Error(w, "not found", status)
			return
		}
		w.Header().Set("Content-Type", "video/x-flv")
		w.Write(FLVHeader(true, true))
		for _, m := range tags {
			w.Write(FLVTag(m))
		}
		w.(http.Flusher).Flush()
		<-r.Context().Done()
	})
	if tls {
		v.server = httptest.NewTLSServer(handler)
	} else {
		v.server = httptest.NewServer(handler)
	}
	t.Cleanup(v.server.Close)
	return v
}

func (v *edgeTestFLVOrigin) port(t *testing.T) string {
	t.Helper()
	u, err := url.Parse(v.server.URL)
	if err != nil {
		t.Fatal(err)
	}
	return u.Port()
}

func (v *edgeTestFLVOrigin) reset() {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.requests = nil
}

func (v *edgeTestFLVOrigin) request(t *testing.T) *http.Request {
	t.Helper()
	v.lock.Lock()
	defer v.lock.Unlock()
	if len(v.requests) != 1 {
		t.Fatalf("origin got %v requests, want 1", len(v.requests))
	}
	return v.requests[0]
}

func edgeTestFLVLB(server *lb.OriginServer) *lbfakes.FakeOriginLoadBalancer {
	loadBalancer := &lbfakes.FakeOriginLoadBalancer{}
	loadBalancer.PickReturns(server, nil)
	return loadBalancer
}

// A closed port, so a test that dials it by mistake fails at once.
func edgeTestClosedPort(t *testing.T) string {
	t.Helper()
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	_, port, _ := net.SplitHostPort(l.Addr().String())
	l.Close()
	return port
}

func TestEdgeFLVUpstream_DialPlaysOriginFLV(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, false, video)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}

	stream := &Stream{TcUrl: "rtmp://example.com/live", StreamName: "livestream?token=abc"}
	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, stream, "http")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}
	defer up.Close()
	edgeTestReadUpstream(t, up, video)

	r := origin.request(t)
	if r.Method != http.MethodGet || r.URL.Path != "/live/livestream.flv" || r.URL.RawQuery != "token=abc" {
		t.Fatalf("origin got %v %v, want GET /live/livestream.flv?token=abc", r.Method, r.URL)
	}
	// The origin picks the vhost by Host, as RTMP picks it by tcUrl.
	if r.Host != "example.com" {
		t.Fatalf("origin got Host %q, want the vhost example.com", r.Host)
	}
}

// An IP or a name without a dot is the default vhost, so the Host stays the
// origin's address.
func TestEdgeFLVUpstream_DialDefaultVhostKeepsOriginHost(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}

	for _, tcUrl := range []string{"rtmp://127.0.0.1:1935/live", "rtmp://localhost/live", "rtmp://__defaultVhost__/live"} {
		origin.reset()
		up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &Stream{TcUrl: tcUrl, StreamName: "livestream"}, "http")
		if err != nil {
			t.Fatalf("%v: dial: %+v", tcUrl, err)
		}
		up.Close()

		if r := origin.request(t); r.Host != "127.0.0.1:"+origin.port(t) || r.URL.Path != "/live/livestream.flv" || r.URL.RawQuery != "" {
			t.Fatalf("%v: origin got Host %q and %v, want 127.0.0.1:%v and /live/livestream.flv", tcUrl, r.Host, r.URL, origin.port(t))
		}
	}
}

// An origin serves HTTPS-FLV on its own port, with a certificate the proxy
// cannot verify, such as the self-signed one SRS ships.
func TestEdgeFLVUpstream_DialFLVSUsesHTTPSPort(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, true, video)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"},
		HTTP: []string{edgeTestClosedPort(t)}, HTTPS: []string{origin.port(t)}}

	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}, "https")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}
	defer up.Close()
	edgeTestReadUpstream(t, up, video)

	if r := origin.request(t); r.TLS == nil || r.URL.Path != "/live/livestream.flv" {
		t.Fatalf("origin got %v, TLS %v, want /live/livestream.flv over TLS", r.URL, r.TLS != nil)
	}
}

func TestEdgeFLVUpstream_DialRefused(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	origin.status = http.StatusNotFound
	stream := &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}

	for _, c := range []struct {
		name   string
		scheme string
		server *lb.OriginServer
	}{
		{"stream not published, 404", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}},
		{"no HTTP server", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}}},
		{"no HTTPS server", "https", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}},
		{"origin down", "http", &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{edgeTestClosedPort(t)}}},
	} {
		if up, err := dialFLVUpstream(context.Background(), newFLVClient(), c.server, stream, c.scheme); err == nil {
			up.Close()
			t.Errorf("%v: dial succeeded", c.name)
		}
	}

}

// The hub closes the upstream to stop a Read blocked on an origin that sends
// nothing.
func TestEdgeFLVUpstream_CloseStopsBlockedRead(t *testing.T) {
	origin := newEdgeTestFLVOrigin(t, false)
	server := &lb.OriginServer{IP: "127.0.0.1", RTMP: []string{"1935"}, HTTP: []string{origin.port(t)}}
	up, err := dialFLVUpstream(context.Background(), newFLVClient(), server, &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"}, "http")
	if err != nil {
		t.Fatalf("dial: %+v", err)
	}

	done := make(chan error, 1)
	go func() {
		_, err := up.Read(context.Background())
		done <- err
	}()
	up.Close()
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("read after close succeeded")
		}
	case <-time.After(edgeTestTimeout):
		t.Fatal("close left the read blocked")
	}
}

// Dials the origin's RTMP port, which these tests keep closed, as the proxy's
// RTMP dial does first, and counts the dials.
func edgeTestRTMPDial(dials *atomic.Int32) Option {
	return WithRTMPDial(func(ctx context.Context, origin *lb.OriginServer, stream *Stream) (RTMPPlay, error) {
		dials.Add(1)
		var d net.Dialer
		c, err := d.DialContext(ctx, "tcp", net.JoinHostPort(origin.IP, origin.RTMP[0]))
		if err != nil {
			return nil, err
		}
		c.Close()
		return nil, errors.New("RTMP port of the test origin is open")
	})
}

func TestEdgeHubs_ProtocolPicksUpstream(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	plain := newEdgeTestFLVOrigin(t, false, video)
	secure := newEdgeTestFLVOrigin(t, true, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)},
		HTTP: []string{plain.port(t)}, HTTPS: []string{secure.port(t)}})

	for _, c := range []struct {
		protocol string
		origin   *edgeTestFLVOrigin
	}{{"flv", plain}, {"flvs", secure}} {
		hubs := NewHubs(context.Background(), loadBalancer, func(v *Hubs) { v.config.Protocol = c.protocol })
		viewer, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
		if err != nil {
			t.Fatalf("%v: join %+v", c.protocol, err)
		}
		if m := edgeTestRead(t, viewer); !bytes.Equal(m.Payload, video.Payload) {
			t.Fatalf("%v: got %+v, want %+v", c.protocol, m, video)
		}
		c.origin.request(t)
		viewer.Leave()
		hubs.Close()
	}

	// The RTMP port is closed, so an RTMP pull fails and, with no retry, closes
	// the viewer.
	var rtmpDials atomic.Int32
	hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) { v.config.Protocol, v.retryTimeout = "rtmp", 0 })
	defer hubs.Close()
	viewer, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream"})
	if err != nil {
		t.Fatalf("rtmp: join %+v", err)
	}
	edgeTestReadError(t, viewer)
	if got := rtmpDials.Load(); got != 1 {
		t.Fatalf("rtmp: %v RTMP dials, want 1", got)
	}
}

// With follow client on, the viewer that starts a hub picks its upstream: an
// HTTP-FLV viewer pulls HTTP-FLV, even when the configured protocol is flvs, and
// an RTMP viewer pulls RTMP. A viewer with no protocol keeps the configured one.
func TestEdgeHubs_FollowClientPicksViewerProtocol(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	plain := newEdgeTestFLVOrigin(t, false, video)
	secure := newEdgeTestFLVOrigin(t, true, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)},
		HTTP: []string{plain.port(t)}, HTTPS: []string{secure.port(t)}})

	for _, c := range []struct {
		name           string
		protocol       string
		followClient   bool
		clientProtocol string
		// Nil when the upstream is RTMP, whose port is closed.
		origin *edgeTestFLVOrigin
	}{
		{"rtmp follows an flv viewer", "rtmp", true, "flv", plain},
		{"flvs follows an flv viewer", "flvs", true, "flv", plain},
		{"flv follows an rtmp viewer", "flv", true, "rtmp", nil},
		{"flvs kept for no client protocol", "flvs", true, "", secure},
		{"flv kept for an rtmp viewer when off", "flv", false, "rtmp", plain},
		{"rtmp kept for an flv viewer when off", "rtmp", false, "flv", nil},
	} {
		plain.reset()
		secure.reset()
		// With no retry, an RTMP pull of the closed port closes the viewer.
		var rtmpDials atomic.Int32
		hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) {
			v.config.Protocol, v.config.FollowClient, v.retryTimeout = c.protocol, c.followClient, 0
		})
		viewer, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", ClientProtocol: c.clientProtocol})
		if err != nil {
			t.Fatalf("%v: join %+v", c.name, err)
		}

		if c.origin == nil {
			edgeTestReadError(t, viewer)
			for _, o := range []*edgeTestFLVOrigin{plain, secure} {
				o.lock.Lock()
				n := len(o.requests)
				o.lock.Unlock()
				if n != 0 {
					t.Fatalf("%v: an FLV origin got %v requests, want an RTMP pull", c.name, n)
				}
			}
			if got := rtmpDials.Load(); got != 1 {
				t.Fatalf("%v: %v RTMP dials, want 1", c.name, got)
			}
		} else {
			if got := rtmpDials.Load(); got != 0 {
				t.Fatalf("%v: %v RTMP dials, want an FLV pull", c.name, got)
			}
			if m := edgeTestRead(t, viewer); !bytes.Equal(m.Payload, video.Payload) {
				t.Fatalf("%v: got %+v, want %+v", c.name, m, video)
			}
			c.origin.request(t)
		}
		viewer.Leave()
		hubs.Close()
	}
}

// Only the viewer that starts a hub picks its upstream: a later viewer of
// another protocol joins the running pull.
func TestEdgeHubs_FollowClientKeepsTheFirstViewersUpstream(t *testing.T) {
	video := edgeTestVideo(40, 0x17, 0x01, 0x00)
	origin := newEdgeTestFLVOrigin(t, false, video)
	loadBalancer := edgeTestFLVLB(&lb.OriginServer{IP: "127.0.0.1", RTMP: []string{edgeTestClosedPort(t)}, HTTP: []string{origin.port(t)}})
	var rtmpDials atomic.Int32
	hubs := NewHubs(context.Background(), loadBalancer, edgeTestRTMPDial(&rtmpDials), func(v *Hubs) { v.config.Protocol, v.config.FollowClient = "rtmp", true })
	defer hubs.Close()

	a, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", ClientProtocol: "flv"})
	if err != nil {
		t.Fatalf("flv viewer: join %+v", err)
	}
	defer a.Leave()
	if m := edgeTestRead(t, a); !bytes.Equal(m.Payload, video.Payload) {
		t.Fatalf("flv viewer: got %+v, want %+v", m, video)
	}

	b, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: "livestream", ClientProtocol: "rtmp"})
	if err != nil {
		t.Fatalf("rtmp viewer: join %+v", err)
	}
	defer b.Leave()
	if m := edgeTestRead(t, b); !bytes.Equal(m.Payload, video.Payload) {
		t.Fatalf("rtmp viewer: got %+v from the cache, want %+v", m, video)
	}
	origin.request(t)
	if got := loadBalancer.PickCallCount(); got != 1 {
		t.Fatalf("picked an origin %v times, want 1", got)
	}
	if got := rtmpDials.Load(); got != 0 {
		t.Fatalf("%v RTMP dials, want the FLV pull of the first viewer only", got)
	}
}
