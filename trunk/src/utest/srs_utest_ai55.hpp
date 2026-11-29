//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI55_HPP
#define SRS_UTEST_AI55_HPP

/*
#include <srs_utest_ai55.hpp>
*/
#include <srs_utest.hpp>

#include <srs_app_edge.hpp>
#include <srs_app_factory.hpp>
#include <srs_app_stream_bridge.hpp>

class MockAppFactoryForEdgePuller;
class SrsMediaPacket;

// The pull of an edge from its origin, which publishes the stream to its RTMP source while it runs, as SrsEdgeIngester
// does.
class MockEdgeIngesterForEdgePuller : public ISrsEdgeIngester
{
public:
    MockAppFactoryForEdgePuller *pulls_;
    ISrsRtmpSource *source_;

public:
    MockEdgeIngesterForEdgePuller(MockAppFactoryForEdgePuller *pulls);
    virtual ~MockEdgeIngesterForEdgePuller();

public:
    virtual srs_error_t initialize(SrsSharedPtr<SrsRtmpSource> s, ISrsPlayEdge *e, ISrsRequest *r);
    virtual srs_error_t start();
    virtual void stop();
};

// The push of an edge to its origin, which counts in its factory how often it starts, stops and sends a message, and
// fails as the factory says.
class MockEdgeForwarderForEdgePuller : public ISrsEdgeForwarder
{
public:
    MockAppFactoryForEdgePuller *pushes_;

public:
    MockEdgeForwarderForEdgePuller(MockAppFactoryForEdgePuller *pushes);
    virtual ~MockEdgeForwarderForEdgePuller();

public:
    virtual void set_queue_size(srs_utime_t queue_size);
    virtual srs_error_t initialize(ISrsPublishEdge *e, ISrsRequest *r);
    virtual srs_error_t start();
    virtual void stop();
    virtual srs_error_t proxy(SrsMediaPacket *msg);
};

// Makes each play edge of the edge puller with a mock pull, and each push to the origin with a mock forwarder, and
// counts how often the edge starts and stops a pull or a push.
class MockAppFactoryForEdgePuller : public SrsAppFactory
{
public:
    int nb_starts_;
    int nb_stops_;
    int nb_pushes_;
    int nb_push_stops_;
    int nb_proxies_;
    srs_error_t push_error_;
    srs_error_t proxy_error_;

public:
    MockAppFactoryForEdgePuller();
    virtual ~MockAppFactoryForEdgePuller();

public:
    virtual SrsPlayEdge *create_play_edge();
    virtual ISrsPublishEdge *create_publish_edge();
};

// A viewer handler that counts the players a source tells it about, and may refuse them.
class MockStreamViewerHandlerForRtmpSource : public ISrsStreamViewerHandler
{
public:
    int nb_starts_;
    int nb_stops_;
    srs_error_t start_error_;

public:
    MockStreamViewerHandlerForRtmpSource();
    virtual ~MockStreamViewerHandlerForRtmpSource();

public:
    virtual srs_error_t on_viewer_start(ISrsRequest *r);
    virtual void on_viewer_stop(ISrsRequest *r);
    virtual srs_error_t on_local_publish(ISrsRequest *r);
    virtual void on_local_unpublish(ISrsRequest *r);
};

#endif
