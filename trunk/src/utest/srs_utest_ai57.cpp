//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai57.hpp>

#include <srs_utest_ai53.hpp>
#include <srs_utest_ai54.hpp>
#include <srs_utest_ai55.hpp>

#include <srs_app_http_source.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_kernel_error.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_protocol_rtmp_stack.hpp>

// The HTTP sources' cleanup timer, which fires every second: it runs once, after the given time has passed since the HTTP
// source of the stream was last used.
static void run_http_cleanup_after(SrsHttpSourceManager *http, srs_utime_t elapsed)
{
    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsHttpSource> src = http->fetch(&req);
    if (src.get()) {
        src->stream_die_at_ -= elapsed;
    }

    srs_error_t err = http->notify(0, 0, 0);
    srs_freep(err);
}

// The push of an edge to its origin. Connecting to the origin is network I/O, so other coroutines run meanwhile, and
// here the HTTP sources' cleanup runs once during the connect.
class MockSlowEdgeForwarder : public MockEdgeForwarderForEdgePuller
{
public:
    SrsHttpSourceManager *http_;
    srs_utime_t elapsed_;

public:
    MockSlowEdgeForwarder(MockAppFactoryForEdgePuller *pushes, SrsHttpSourceManager *http, srs_utime_t elapsed)
        : MockEdgeForwarderForEdgePuller(pushes)
    {
        http_ = http;
        elapsed_ = elapsed;
    }

public:
    virtual srs_error_t start()
    {
        run_http_cleanup_after(http_, elapsed_);
        return MockEdgeForwarderForEdgePuller::start();
    }
};

class MockSlowPushFactory : public MockAppFactoryForEdgePuller
{
public:
    SrsHttpSourceManager *http_;
    srs_utime_t elapsed_;

public:
    MockSlowPushFactory()
    {
        http_ = NULL;
        elapsed_ = 0;
    }

public:
    virtual ISrsPublishEdge *create_publish_edge()
    {
        SrsPublishEdge *edge = new SrsPublishEdge();
        srs_freep(edge->forwarder_);
        edge->forwarder_ = new MockSlowEdgeForwarder(this, http_, elapsed_);
        return edge;
    }
};

// An edge with http_remux on, its RTMP source of live/livestream, and the HTTP source of the stream, such as one a
// previous publish of the encoder left.
class HttpSourceCleanupEdge
{
public:
    MockAppConfigForHttpSource config_;
    MockRtmpSourcesForStreamBridges rtmp_;
    MockRtcSourcesForStreamBridges rtc_;
    MockSlowPushFactory pushes_;
    SrsEdgePuller puller_;
    SrsHttpSourceManager http_;
    MockHttpSourceHandler handler_;
    MockSrsRequest req_;
    SrsSharedPtr<SrsRtmpSource> source_;
    SrsSharedPtr<SrsHttpSource> http_source_;

public:
    HttpSourceCleanupEdge(srs_utime_t connect_elapsed) : req_("__defaultVhost__", "live", "livestream")
    {
        config_.edge_ = true;
        pushes_.http_ = &http_;
        pushes_.elapsed_ = connect_elapsed;
        rtmp_.config_ = &config_;
        rtmp_.rtc_sources_ = &rtc_;
        rtmp_.app_factory_ = &pushes_;
        rtmp_.viewer_handler_ = &puller_;
        puller_.config_ = &config_;
        puller_.rtmp_sources_ = &rtmp_;
        puller_.app_factory_ = &pushes_;
        http_.set_viewer_handler(&puller_);
    }

public:
    srs_error_t initialize()
    {
        srs_error_t err = srs_success;

        if ((err = rtmp_.fetch_or_create(&req_, source_)) != srs_success) {
            return srs_error_wrap(err, "rtmp source");
        }
        source_->http_sources_ = &http_;

        if ((err = http_.fetch_or_create(&req_, http_source_)) != srs_success) {
            return srs_error_wrap(err, "http source");
        }
        http_source_->config_ = &config_;
        http_source_->handler_ = &handler_;

        return err;
    }

    // The HTTP source a new HTTP-FLV player of the stream gets from the pool, if any.
    SrsHttpSource *pooled()
    {
        return http_.fetch(&req_).get();
    }
};

// Feeds an AAC sequence header and one AAC frame to the RTMP source.
static srs_error_t publish_two_audio(SrsSharedPtr<SrsRtmpSource> &source)
{
    srs_error_t err = srs_success;

    static const uint8_t sh[] = {0xaf, 0x00, 0x12, 0x10};
    static const uint8_t frame[] = {0xaf, 0x01, 0x21, 0x00};
    for (int i = 0; i < 2; i++) {
        SrsRtmpCommonMessage msg;
        const uint8_t *data = i == 0 ? sh : frame;
        msg.header_.initialize_audio(4, i * 23, 1);
        msg.create_payload(4);
        memcpy(msg.payload(), data, 4);
        if ((err = source->on_audio(&msg)) != srs_success) {
            return srs_error_wrap(err, "audio");
        }
    }

    return err;
}

// An encoder publishes to the edge, whose push connects to the origin after the given time, then an HTTP-FLV player
// plays the stream. Over the whole publish the pool keeps the HTTP source the publisher feeds, the player gets that
// source and the publisher's audio, and after the unpublish the cleanup drops the source once it is idle.
static void edge_publish_http_player(srs_utime_t connect_elapsed)
{
    srs_error_t err;

    HttpSourceCleanupEdge edge(connect_elapsed);
    HELPER_ASSERT_SUCCESS(edge.initialize());
    SrsHttpSource *fed = edge.http_source_.get();

    HELPER_ASSERT_SUCCESS(edge.source_->on_publish());
    EXPECT_EQ(1, edge.pushes_.nb_pushes_);
    EXPECT_EQ(1, edge.handler_.nb_mounts_);
    EXPECT_TRUE(edge.pooled() == fed) << "the pool dropped the HTTP source the publisher feeds";

    // Published, so the cleanup keeps the source however long it runs.
    run_http_cleanup_after(&edge.http_, SRS_HTTP_SOURCE_CLEANUP + 1);
    EXPECT_TRUE(edge.pooled() == fed);

    SrsSharedPtr<SrsHttpSource> player_http;
    HELPER_ASSERT_SUCCESS(edge.http_.fetch_or_create(&edge.req_, player_http));
    EXPECT_TRUE(player_http.get() == fed) << "the player reads an HTTP source the publisher does not feed";

    SrsHttpConsumer *consumer = NULL;
    HELPER_ASSERT_SUCCESS(player_http->create_consumer(consumer));
    HELPER_EXPECT_SUCCESS(publish_two_audio(edge.source_));

    SrsMessageArray msgs(32);
    int count = 0;
    HELPER_EXPECT_SUCCESS(consumer->dump_packets(&msgs, count));
    msgs.free(count);
    EXPECT_EQ(2, count) << "the HTTP player got no audio of the publisher";

    srs_freep(consumer);
    player_http = SrsSharedPtr<SrsHttpSource>();
    edge.source_->on_unpublish();
    EXPECT_EQ(1, edge.handler_.nb_unmounts_);

    // Done: the cleanup waits from the unpublish, then drops the idle source.
    run_http_cleanup_after(&edge.http_, 0);
    EXPECT_TRUE(edge.pooled() == fed);
    run_http_cleanup_after(&edge.http_, SRS_HTTP_SOURCE_CLEANUP + 1);
    EXPECT_TRUE(edge.pooled() == NULL) << "the edge leaks the HTTP source after the publisher is done";
}

// The push connects at once, so no cleanup runs during the connect.
VOID TEST(HttpSourceCleanupTest, EdgePublisherFastPush_HttpPlayerGetsStream)
{
    edge_publish_http_player(0);
}

// The cleanup runs during a push that connects slower than the cleanup delay.
VOID TEST(HttpSourceCleanupTest, EdgePublisherSlowPush_HttpPlayerGetsStream)
{
    edge_publish_http_player(SRS_HTTP_SOURCE_CLEANUP + 1);
}

// The push to the origin fails after a slow connect, so the publish is refused and the publisher is done: the pool
// kept the source during the connect, and the cleanup drops it after the publisher is done.
VOID TEST(HttpSourceCleanupTest, EdgePublisherPushFails_SourceCleanedUp)
{
    srs_error_t err;

    HttpSourceCleanupEdge edge(SRS_HTTP_SOURCE_CLEANUP + 1);
    HELPER_ASSERT_SUCCESS(edge.initialize());
    SrsHttpSource *fed = edge.http_source_.get();
    edge.pushes_.push_error_ = srs_error_new(ERROR_SOCKET_TIMEOUT, "connect origin");

    HELPER_EXPECT_FAILED(edge.source_->on_publish());
    EXPECT_EQ(1, edge.pushes_.nb_pushes_);
    EXPECT_EQ(0, edge.handler_.nb_mounts_);
    EXPECT_TRUE(edge.pooled() == fed) << "the pool dropped the HTTP source during the connect";

    // The connection cleans up the refused publish.
    edge.source_->on_unpublish();
    EXPECT_EQ(0, edge.handler_.nb_unmounts_);

    run_http_cleanup_after(&edge.http_, 0);
    EXPECT_TRUE(edge.pooled() == fed);
    run_http_cleanup_after(&edge.http_, SRS_HTTP_SOURCE_CLEANUP + 1);
    EXPECT_TRUE(edge.pooled() == NULL) << "the edge leaks the HTTP source of a refused publish";

}
