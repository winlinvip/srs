//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai57.hpp>

#include <srs_utest_ai53.hpp>
#include <srs_utest_ai54.hpp>

#include <srs_app_edge.hpp>
#include <srs_app_http_source.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_app_stream_token.hpp>
#include <srs_kernel_error.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_protocol_rtmp_stack.hpp>

MockSlowEdgeForwarderForHttpSources::MockSlowEdgeForwarderForHttpSources(MockAppFactoryForEdgePuller *pushes, SrsHttpSourceManager *http_sources, srs_utime_t connect_time)
    : MockEdgeForwarderForEdgePuller(pushes)
{
    http_sources_ = http_sources;
    connect_time_ = connect_time;
}

MockSlowEdgeForwarderForHttpSources::~MockSlowEdgeForwarderForHttpSources()
{
}

srs_error_t MockSlowEdgeForwarderForHttpSources::start()
{
    srs_error_t err = MockEdgeForwarderForEdgePuller::start();

    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsHttpSource> source = http_sources_->fetch(&req);
    if (source.get()) {
        source->stream_die_at_ -= connect_time_;
    }

    srs_error_t r0 = http_sources_->notify(0, 0, 0);
    srs_freep(r0);

    return err;
}

MockSlowPushFactoryForHttpSources::MockSlowPushFactoryForHttpSources()
{
    http_sources_ = NULL;
    connect_time_ = 0;
}

MockSlowPushFactoryForHttpSources::~MockSlowPushFactoryForHttpSources()
{
}

ISrsPublishEdge *MockSlowPushFactoryForHttpSources::create_publish_edge()
{
    SrsPublishEdge *edge = new SrsPublishEdge();
    srs_freep(edge->forwarder_);
    edge->forwarder_ = new MockSlowEdgeForwarderForHttpSources(this, http_sources_, connect_time_);
    return edge;
}

// An encoder publishes to an edge with http_remux on, and its push to the origin takes over 3s to connect, while the
// HTTP source of its stream, left by its last publish, has no player. The encoder holds the stream's publish token, as
// the RTMP connection does. An HTTP-FLV player then plays the stream: it reads the HTTP source the encoder feeds, and
// gets the encoder's audio.
VOID TEST(HttpSourceCleanupTest, EdgePublisherSlowPush_HttpPlayerGetsStream)
{
    srs_error_t err;

    MockAppConfigForHttpSource config;
    config.edge_ = true;
    MockRtmpSourcesForStreamBridges rtmp;
    MockRtcSourcesForStreamBridges rtc;
    MockSlowPushFactoryForHttpSources pushes;
    SrsEdgePuller puller;
    SrsStreamPublishTokenManager tokens;
    SrsHttpSourceManager http;
    MockHttpSourceHandler handler;
    MockSrsRequest req("__defaultVhost__", "live", "livestream");

    http.stream_publish_tokens_ = &tokens;
    http.set_viewer_handler(&puller);
    pushes.http_sources_ = &http;
    pushes.connect_time_ = 3 * SRS_UTIME_SECONDS + 1;
    rtmp.config_ = &config;
    rtmp.rtc_sources_ = &rtc;
    rtmp.app_factory_ = &pushes;
    rtmp.viewer_handler_ = &puller;
    puller.config_ = &config;
    puller.rtmp_sources_ = &rtmp;
    puller.app_factory_ = &pushes;

    SrsSharedPtr<SrsRtmpSource> source;
    HELPER_ASSERT_SUCCESS(rtmp.fetch_or_create(&req, source));
    source->http_sources_ = &http;

    SrsSharedPtr<SrsHttpSource> last;
    HELPER_ASSERT_SUCCESS(http.fetch_or_create(&req, last));
    last->config_ = &config;
    last->handler_ = &handler;

    SrsStreamPublishToken *token = NULL;
    HELPER_ASSERT_SUCCESS(tokens.acquire_token(&req, token));
    SrsUniquePtr<SrsStreamPublishToken> token_ptr(token);

    HELPER_ASSERT_SUCCESS(source->on_publish());
    EXPECT_EQ(1, pushes.nb_pushes_);
    EXPECT_EQ(1, handler.nb_mounts_);

    SrsSharedPtr<SrsHttpSource> played;
    HELPER_ASSERT_SUCCESS(http.fetch_or_create(&req, played));
    EXPECT_TRUE(played.get() == last.get());

    SrsHttpConsumer *consumer = NULL;
    HELPER_ASSERT_SUCCESS(played->create_consumer(consumer));
    SrsUniquePtr<SrsHttpConsumer> consumer_ptr(consumer);

    static const uint8_t sh[] = {0xaf, 0x00, 0x12, 0x10};
    static const uint8_t frame[] = {0xaf, 0x01, 0x21, 0x00};
    for (int i = 0; i < 2; i++) {
        SrsRtmpCommonMessage msg;
        msg.header_.initialize_audio(4, i * 23, 1);
        msg.create_payload(4);
        memcpy(msg.payload(), i == 0 ? sh : frame, 4);
        HELPER_EXPECT_SUCCESS(source->on_audio(&msg));
    }

    SrsMessageArray msgs(32);
    int count = 0;
    HELPER_EXPECT_SUCCESS(consumer->dump_packets(&msgs, count));
    msgs.free(count);
    EXPECT_EQ(2, count);

    source->on_unpublish();
}
