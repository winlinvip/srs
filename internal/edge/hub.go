// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"
	"net"
	"net/url"
	"slices"
	"strings"
	"sync"
	"time"

	"srsx/internal/errors"
	"srsx/internal/lb"
	"srsx/internal/logger"
	"srsx/internal/utils"
)

const hubLinger = 3 * time.Second

const viewerQueueSize = 1024

// After an upstream error the hub picks an origin again and keeps its viewers.
// It waits the interval between failed attempts, and closes its viewers when no
// upstream delivered a message for the timeout.
const (
	hubRetryInterval = 1 * time.Second
	hubRetryTimeout  = 30 * time.Second
)

var (
	ErrViewerOverflow = errors.New("edge viewer queue overflow")
	ErrHubsClosed     = errors.New("edge hubs closed")
)

type Stream struct {
	TcUrl      string
	StreamName string
	// The viewer's protocol, rtmp or flv, which the upstream of the hub this
	// viewer starts follows when the hubs follow the client.
	ClientProtocol string
}

func (v *Stream) Key() (string, error) {
	return utils.BuildRTMPStreamURL(v.TcUrl, v.StreamName)
}

func (v *Stream) WithVhost(vhost string) (*Stream, error) {
	if vhost == "" {
		return v, nil
	}

	u, err := url.Parse(v.TcUrl)
	if err != nil {
		return nil, errors.Wrapf(err, "parse tcUrl %v", v.TcUrl)
	}
	if port := u.Port(); port != "" {
		u.Host = net.JoinHostPort(vhost, port)
	} else {
		u.Host = vhost
	}

	// The configured vhost replaces a vhost in the query too, which the key and
	// the origin would take over the host.
	u.RawQuery = withoutVhostParams(u.RawQuery)

	transformed := *v
	transformed.TcUrl = u.String()
	if name, query, ok := strings.Cut(v.StreamName, "?"); ok {
		transformed.StreamName = name
		if query = withoutVhostParams(query); query != "" {
			transformed.StreamName = name + "?" + query
		}
	}
	return &transformed, nil
}

// Removes the vhost and domain parameters and keeps the others as they are.
func withoutVhostParams(query string) string {
	var kept []string
	for _, param := range strings.Split(query, "&") {
		key, _, _ := strings.Cut(param, "=")
		if param != "" && key != "vhost" && key != "domain" {
			kept = append(kept, param)
		}
	}
	return strings.Join(kept, "&")
}

// The hub closes the upstream to stop a blocked Read.
type upstream interface {
	Read(ctx context.Context) (*Message, error)
	Close() error
}

type Config struct {
	GopCache bool
	// The upstream protocol, rtmp, flv or flvs.
	Protocol     string
	FollowClient bool
	// Replaces the vhost of every stream, for the origin and the hub key.
	Vhost string
}

type Option func(*Hubs)

func WithConfig(config Config) Option {
	return func(v *Hubs) {
		v.config = config
	}
}

func WithRTMPDial(dial RTMPDial) Option {
	return func(v *Hubs) {
		v.rtmpDial = dial
	}
}

func WithQueueSize(n int) Option {
	return func(v *Hubs) {
		v.queueSize = n
	}
}

func WithRetry(interval, timeout time.Duration) Option {
	return func(v *Hubs) {
		v.retryInterval, v.retryTimeout = interval, timeout
	}
}

// Replaces time.AfterFunc for the linger, returning the timer's Stop.
func WithAfterFunc(afterFunc func(d time.Duration, f func()) func() bool) Option {
	return func(v *Hubs) {
		v.afterFunc = afterFunc
	}
}

// The registry of hubs, keyed by stream URL. A hub is in the registry exactly
// while it is open. Lock order: Hubs.lock, then hub.lock.
type Hubs struct {
	ctx    context.Context
	cancel context.CancelFunc
	wg     sync.WaitGroup

	loadBalancer lb.OriginLoadBalancer

	config        Config
	rtmpDial      RTMPDial
	queueSize     int
	retryInterval time.Duration
	retryTimeout  time.Duration
	afterFunc     func(d time.Duration, f func()) func() bool
	// Tests replace this func.
	dial func(ctx context.Context, stream *Stream, origin *lb.OriginServer) (upstream, error)

	lock   sync.Mutex
	closed bool
	hubs   map[string]*hub
}

func NewHubs(ctx context.Context, loadBalancer lb.OriginLoadBalancer, opts ...Option) *Hubs {
	v := &Hubs{
		loadBalancer: loadBalancer,
		config:       Config{GopCache: true, Protocol: "rtmp"}, queueSize: viewerQueueSize,
		retryInterval: hubRetryInterval, retryTimeout: hubRetryTimeout,
		hubs: make(map[string]*hub),
	}
	v.ctx, v.cancel = context.WithCancel(ctx)

	flvClient := newFLVClient()
	v.dial = func(ctx context.Context, stream *Stream, origin *lb.OriginServer) (upstream, error) {
		protocol := v.config.Protocol
		if v.config.FollowClient && stream.ClientProtocol != "" {
			protocol = stream.ClientProtocol
		}

		switch protocol {
		case "flv":
			return dialFLVUpstream(ctx, flvClient, origin, stream, "http")
		case "flvs":
			return dialFLVUpstream(ctx, flvClient, origin, stream, "https")
		}
		return dialRTMPUpstream(ctx, v.rtmpDial, origin, stream)
	}
	v.afterFunc = func(d time.Duration, f func()) func() bool {
		return time.AfterFunc(d, f).Stop
	}

	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *Hubs) Config() Config {
	return v.config
}

func (v *Hubs) Close() error {
	v.lock.Lock()
	v.closed = true
	v.lock.Unlock()

	v.cancel()
	v.wg.Wait()
	return nil
}

func (v *Hubs) Count() (hubs, viewers int) {
	v.lock.Lock()
	defer v.lock.Unlock()

	for _, hub := range v.hubs {
		hub.lock.Lock()
		viewers += len(hub.viewers)
		hub.lock.Unlock()
	}
	return len(v.hubs), viewers
}

func (v *Hubs) Join(ctx context.Context, clientStream *Stream) (*Viewer, error) {
	stream, err := clientStream.WithVhost(v.config.Vhost)
	if err != nil {
		return nil, errors.Wrapf(err, "edge stream %v/%v", clientStream.TcUrl, clientStream.StreamName)
	}

	key, err := stream.Key()
	if err != nil {
		return nil, errors.Wrapf(err, "edge stream %v/%v", stream.TcUrl, stream.StreamName)
	}

	v.lock.Lock()
	defer v.lock.Unlock()

	if v.closed {
		return nil, ErrHubsClosed
	}

	if h, ok := v.hubs[key]; ok {
		return h.join(stream), nil
	}

	h := newHub(v, key)
	v.hubs[key] = h
	viewer := h.join(stream)

	hubCtx, cancel := context.WithCancel(logger.WithContext(v.ctx))
	h.cancel = cancel
	logger.Debug(ctx, "Edge hub %v starts for %v/%v, client %v", key, stream.TcUrl, stream.StreamName, clientStream.TcUrl)

	v.wg.Add(1)
	go func() {
		defer v.wg.Done()
		h.pull(hubCtx, viewer)
	}()
	return viewer, nil
}

// Picks the stream's origin, or, after the failed ones broke the pull, another
// one. With no other origin, such as the single default backend, it picks the
// stream again, which may give a failed origin back once it restarts.
func (v *Hubs) pickOrigin(ctx context.Context, streamURL string, failed []*lb.OriginServer) (*lb.OriginServer, error) {
	if len(failed) > 0 {
		origin, err := v.loadBalancer.Repick(ctx, streamURL, failed)
		if err == nil {
			return origin, nil
		}
		logger.Debug(ctx, "Edge hub %v keeps the pick, %v", streamURL, err)
	}

	origin, err := v.loadBalancer.Pick(ctx, streamURL)
	if err != nil {
		return nil, errors.Wrapf(err, "pick origin for %v", streamURL)
	}
	return origin, nil
}

// Called with no lock held.
func (v *Hubs) fail(h *hub, err error) {
	v.lock.Lock()
	defer v.lock.Unlock()

	h.lock.Lock()
	defer h.lock.Unlock()

	if h.closed {
		return
	}
	h.closed = true
	delete(v.hubs, h.key)
	h.cancel()

	for viewer := range h.viewers {
		viewer.close(err)
	}
	h.viewers = nil
}

func (v *Hubs) expire(h *hub, generation int) {
	v.lock.Lock()
	defer v.lock.Unlock()

	h.lock.Lock()
	defer h.lock.Unlock()

	if h.closed || len(h.viewers) > 0 || h.lingerGeneration != generation {
		return
	}
	h.closed = true
	delete(v.hubs, h.key)
	h.cancel()
	logger.Debug(v.ctx, "Edge hub %v stops, no viewer", h.key)
}

type hub struct {
	hubs   *Hubs
	key    string
	cancel context.CancelFunc

	lock    sync.Mutex
	closed  bool
	cache   *cache
	viewers map[*Viewer]struct{}
	// A linger timer that fires after a later join or leave finds another
	// generation and does nothing.
	lingerGeneration int
	stopLinger       func() bool
	// Counts the joins, which orders the viewers from the oldest.
	joins int
}

func newHub(hubs *Hubs, key string) *hub {
	return &hub{
		hubs: hubs, key: key,
		cache:   newCache(hubs.config.GopCache),
		viewers: make(map[*Viewer]struct{}),
	}
}

// Called with the registry lock held, on a hub in the registry.
func (v *hub) join(stream *Stream) *Viewer {
	v.lock.Lock()
	defer v.lock.Unlock()

	v.joins++
	viewer := &Viewer{
		hub:     v,
		stream:  stream,
		join:    v.joins,
		pending: v.cache.Dump(),
		queue:   make(chan *Message, v.hubs.queueSize),
		done:    make(chan struct{}),
	}
	v.viewers[viewer] = struct{}{}

	v.lingerGeneration++
	if v.stopLinger != nil {
		v.stopLinger()
		v.stopLinger = nil
	}
	return viewer
}

func (v *hub) leave(viewer *Viewer) {
	v.lock.Lock()
	defer v.lock.Unlock()

	if _, ok := v.viewers[viewer]; !ok {
		return
	}
	delete(v.viewers, viewer)
	v.startLingerIfEmpty()
}

// Called with the hub lock held.
func (v *hub) startLingerIfEmpty() {
	if v.closed || len(v.viewers) > 0 || v.stopLinger != nil {
		return
	}
	v.lingerGeneration++
	generation := v.lingerGeneration
	v.stopLinger = v.hubs.afterFunc(hubLinger, func() {
		v.hubs.expire(v, generation)
	})
}

// Plays the stream to the viewers, with the request of the first viewer. After
// an upstream error it picks the stream again, excluding every origin that
// failed since an upstream last delivered, and keeps its viewers, until no
// upstream delivered a message for the retry timeout.
//
// After an attempt that delivered nothing, the next one plays the request of
// the newest viewer not tried since an upstream last delivered, because the
// origin may refuse one viewer's request, such as its token, and play another's.
func (v *hub) pull(ctx context.Context, first *Viewer) {
	current := first
	tried := map[*Viewer]bool{first: true}
	var failed []*lb.OriginServer
	var failingSince time.Time
	for {
		origin, err := v.hubs.pickOrigin(ctx, v.key, failed)
		delivered := false
		if err == nil {
			delivered, err = v.play(ctx, current.stream, origin)
			if delivered {
				failed = nil
			}
			if !slices.ContainsFunc(failed, func(server *lb.OriginServer) bool { return server.ID() == origin.ID() }) {
				failed = append(failed, origin)
			}
		}
		if ctx.Err() != nil {
			v.hubs.fail(v, errors.Wrapf(err, "edge hub %v upstream", v.key))
			return
		}

		now := time.Now()
		if delivered || failingSince.IsZero() {
			failingSince = now
		}
		if now.Sub(failingSince) >= v.hubs.retryTimeout {
			logger.Warn(ctx, "Edge hub %v gives up, no upstream for %v, err %+v", v.key, now.Sub(failingSince), err)
			v.hubs.fail(v, errors.Wrapf(err, "edge hub %v upstream", v.key))
			return
		}
		logger.Warn(ctx, "Edge hub %v upstream err %+v, picks an origin again", v.key, err)

		// An upstream that played is replaced at once, so the viewers wait the
		// least, and its request, which the origin played, is kept.
		if delivered {
			clear(tried)
			tried[current] = true
			continue
		}
		if next := v.nextViewer(tried); next != nil {
			current = next
			tried[next] = true
		}
		select {
		case <-ctx.Done():
		case <-time.After(v.hubs.retryInterval):
		}
	}
}

// The newest viewer not in tried, or, when every viewer was tried, the newest
// viewer after tried is cleared. Nil when the hub has no viewer.
func (v *hub) nextViewer(tried map[*Viewer]bool) *Viewer {
	v.lock.Lock()
	defer v.lock.Unlock()

	var newest, newestUntried *Viewer
	for viewer := range v.viewers {
		if newest == nil || viewer.join > newest.join {
			newest = viewer
		}
		if !tried[viewer] && (newestUntried == nil || viewer.join > newestUntried.join) {
			newestUntried = viewer
		}
	}
	if newestUntried != nil {
		return newestUntried
	}
	clear(tried)
	return newest
}

// Plays the stream from the origin into the hub until the upstream fails, and
// reports whether it delivered a message.
func (v *hub) play(ctx context.Context, stream *Stream, origin *lb.OriginServer) (bool, error) {
	up, err := v.hubs.dial(ctx, stream, origin)
	if err != nil {
		return false, errors.Wrapf(err, "dial origin %v", origin)
	}
	defer up.Close()
	stop := context.AfterFunc(ctx, func() { up.Close() })
	defer stop()

	// The cache of a failed origin does not mix with the media of the new one.
	v.resetCache()
	logger.Debug(ctx, "Edge hub %v plays origin %v", v.key, origin)

	delivered := false
	for {
		m, err := up.Read(ctx)
		if err != nil {
			return delivered, errors.Wrapf(err, "read origin %v", origin)
		}
		delivered = true
		v.fanOut(m)
	}
}

func (v *hub) resetCache() {
	v.lock.Lock()
	defer v.lock.Unlock()
	v.cache = newCache(v.hubs.config.GopCache)
}

func (v *hub) fanOut(m *Message) {
	v.lock.Lock()
	defer v.lock.Unlock()

	v.cache.Update(m)
	for viewer := range v.viewers {
		select {
		case viewer.queue <- m:
		default:
			delete(v.viewers, viewer)
			viewer.close(ErrViewerOverflow)
		}
	}
	v.startLingerIfEmpty()
}

type Viewer struct {
	hub *hub
	// The viewer's request with the configured vhost, which the hub plays from
	// the origin when it tries this viewer.
	stream *Stream
	// The order of the viewer's join in its hub.
	join int
	// The cache at join. Only the viewer's reader touches it.
	pending []*Message
	queue   chan *Message
	done    chan struct{}
	// Set before done is closed.
	err error
}

// Called with the hub lock held.
func (v *Viewer) close(err error) {
	v.err = err
	close(v.done)
}

func (v *Viewer) Read(ctx context.Context) (*Message, error) {
	if len(v.pending) > 0 {
		m := v.pending[0]
		v.pending = v.pending[1:]
		return m, nil
	}

	select {
	case <-v.done:
		return nil, v.err
	default:
	}

	select {
	case m := <-v.queue:
		return m, nil
	case <-v.done:
		return nil, v.err
	case <-ctx.Done():
		return nil, ctx.Err()
	}
}

func (v *Viewer) Leave() {
	v.hub.leave(v)
}

// The cached messages the viewer has not read yet, which Read returns first.
func (v *Viewer) Pending() []*Message {
	return v.pending
}

// Closed when the hub closes the viewer, such as on overflow or when the hub
// gives up its upstream.
func (v *Viewer) Done() <-chan struct{} {
	return v.done
}

// Why the hub closed the viewer, set once Done is closed.
func (v *Viewer) Err() error {
	return v.err
}
