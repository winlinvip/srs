// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package edge

import (
	"context"
	"errors"
	"strings"
	"sync"
	"testing"
	"time"

	"srsx/internal/lb"
	"srsx/internal/lb/lbfakes"
)

// An origin that checks each play's token, as an on_play hook does: it refuses
// every request but token=good, and records the requests it got.
type edgeTestAuthOrigin struct {
	lock   sync.Mutex
	played []string
	media  *Message
}

func (v *edgeTestAuthOrigin) dial(ctx context.Context, stream *Stream, origin *lb.OriginServer) (upstream, error) {
	v.lock.Lock()
	v.played = append(v.played, stream.StreamName)
	v.lock.Unlock()
	if !strings.Contains(stream.StreamName, "token=good") {
		return nil, errors.New("origin refused the play, on_play denied")
	}
	up := newFakeEdgeUpstream()
	up.messages <- v.media
	return up, nil
}

func (v *edgeTestAuthOrigin) requests() []string {
	v.lock.Lock()
	defer v.lock.Unlock()
	return append([]string(nil), v.played...)
}

func newEdgeTestAuthHubs(t *testing.T, origin *edgeTestAuthOrigin) *Hubs {
	t.Helper()
	fakeLB := &lbfakes.FakeOriginLoadBalancer{}
	fakeLB.PickReturns(edgeTestOriginA, nil)
	fakeLB.RepickReturns(edgeTestOriginA, nil)
	hubs := NewHubs(context.Background(), fakeLB, func(v *Hubs) {
		v.dial = origin.dial
		v.retryInterval = 10 * time.Millisecond
		v.retryTimeout = 2 * time.Second
	})
	t.Cleanup(func() { hubs.Close() })
	return hubs
}

func edgeTestJoinStream(t *testing.T, hubs *Hubs, streamName string) *Viewer {
	t.Helper()
	viewer, err := hubs.Join(context.Background(), &Stream{TcUrl: "rtmp://127.0.0.1/live", StreamName: streamName})
	if err != nil {
		t.Fatalf("join %v: %+v", streamName, err)
	}
	t.Cleanup(viewer.Leave)
	return viewer
}

// The origin refuses viewer X, the first, and plays viewer Y, who joins the
// same stream later. The hub retries with Y's request, so Y gets the stream,
// as the C++ edge did by taking a new player's auth.
func TestEdgeHubs_RefusedFirstViewerDoesNotBlockValidViewer(t *testing.T) {
	origin := &edgeTestAuthOrigin{media: edgeTestVideo(40, 0x17, 0x01)}
	hubs := newEdgeTestAuthHubs(t, origin)

	edgeTestJoinStream(t, hubs, "livestream?token=bad")
	y := edgeTestJoinStream(t, hubs, "livestream?token=good")

	if m := edgeTestRead(t, y); m != origin.media {
		t.Fatalf("viewer Y got %+v, want %+v; the origin got %v", m, origin.media, origin.requests())
	}
	if got := origin.requests(); got[0] != "livestream?token=bad" {
		t.Fatalf("the origin got %v first, want the first viewer's livestream?token=bad", got[0])
	}
}

// Refused viewers that keep joining after Y do not starve Y: every viewer's
// request is tried before one is tried again.
func TestEdgeHubs_RefusedViewersJoiningLaterDoNotStarveValidViewer(t *testing.T) {
	origin := &edgeTestAuthOrigin{media: edgeTestVideo(40, 0x17, 0x01)}
	hubs := newEdgeTestAuthHubs(t, origin)

	edgeTestJoinStream(t, hubs, "livestream?token=bad1")
	y := edgeTestJoinStream(t, hubs, "livestream?token=good")
	for _, token := range []string{"bad2", "bad3", "bad4"} {
		edgeTestJoinStream(t, hubs, "livestream?token="+token)
	}

	if m := edgeTestRead(t, y); m != origin.media {
		t.Fatalf("viewer Y got %+v, want %+v; the origin got %v", m, origin.media, origin.requests())
	}
	if got := origin.requests(); len(got) > 5 {
		t.Fatalf("the origin got %v requests before Y's, want at most one per viewer: %v", len(got)-1, got)
	}
}
