//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai58.hpp>

#include <srs_utest_ai53.hpp>
#include <srs_utest_ai54.hpp>
#include <srs_utest_ai56.hpp>

#include <srs_app_http_source.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_kernel_error.hpp>
#include <srs_protocol_http_client.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_protocol_rtmp_stack.hpp>

// The HTTP sources' cleanup timer, run once after the given time since the HTTP source was last used.
static void ai58_run_http_cleanup_after(SrsHttpSourceManager *http, srs_utime_t elapsed)
{
    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsHttpSource> src = http->fetch(&req);
    if (src.get()) {
        src->stream_die_at_ -= elapsed;
    }

    srs_error_t err = http->notify(0, 0, 0);
    srs_freep(err);
}

// An origin hub whose publish waits on a slow dynamic-forward backend: SrsOriginHub::on_publish calls
// create_forwarders, which calls hooks_->on_forward_backend, an HTTP request, so the HTTP sources' cleanup timer runs.
class Ai58SlowBackendHub : public MockOriginHubForBridge
{
public:
    SrsHttpSourceManager *http_;
    srs_utime_t elapsed_;

public:
    Ai58SlowBackendHub(SrsHttpSourceManager *http, srs_utime_t elapsed)
    {
        http_ = http;
        elapsed_ = elapsed;
    }

public:
    virtual srs_error_t on_publish()
    {
        ai58_run_http_cleanup_after(http_, elapsed_);
        return MockOriginHubForBridge::on_publish();
    }
};

static srs_error_t ai58_publish_two_audio(SrsSharedPtr<SrsRtmpSource> &source)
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

// An RTMP encoder republishes to an origin with http_remux and forward.backend. The HTTP source of the stream is
// idle for idle_before, as the encoder's previous publish left it, and the backend answers in backend_elapsed. The
// HTTP-FLV players of the publish must read the HTTP source the publisher feeds.
static void ai58_republish_and_play(srs_utime_t idle_before, srs_utime_t backend_elapsed)
{
    srs_error_t err;

    MockAppConfigForHttpSource config;
    MockRtcSourcesForStreamBridges rtc;
    SrsHttpSourceManager http;
    MockHttpSourceHandler handler;
    MockAppFactoryForOriginHubs hub_factory;
    SrsOriginHubManager hubs;
    hubs.app_factory_ = &hub_factory;
    hub_factory.next_ = new Ai58SlowBackendHub(&http, backend_elapsed);

    MockRtmpSourcesForStreamBridges rtmp;
    rtmp.config_ = &config;
    rtmp.rtc_sources_ = &rtc;
    rtmp.origin_hubs_ = &hubs;

    MockSrsRequest req("__defaultVhost__", "live", "livestream");
    SrsSharedPtr<SrsRtmpSource> source;
    HELPER_ASSERT_SUCCESS(rtmp.fetch_or_create(&req, source));
    source->http_sources_ = &http;

    SrsSharedPtr<SrsHttpSource> fed_ptr;
    HELPER_ASSERT_SUCCESS(http.fetch_or_create(&req, fed_ptr));
    fed_ptr->config_ = &config;
    fed_ptr->handler_ = &handler;
    fed_ptr->stream_die_at_ -= idle_before;
    SrsHttpSource *fed = fed_ptr.get();
    fed_ptr = SrsSharedPtr<SrsHttpSource>();

    HELPER_ASSERT_SUCCESS(source->on_publish());
    EXPECT_EQ(1, handler.nb_mounts_);
    EXPECT_TRUE(http.fetch(&req).get() == fed) << "the pool dropped the HTTP source the publisher feeds";

    // An HTTP-FLV player of the mounted stream, as SrsLiveStream::serve_http_impl gets it.
    SrsSharedPtr<SrsHttpSource> player_http;
    HELPER_ASSERT_SUCCESS(http.fetch_or_create(&req, player_http));
    player_http->config_ = &config;
    player_http->handler_ = &handler;
    EXPECT_TRUE(player_http.get() == fed) << "the player reads an HTTP source the publisher does not feed";

    SrsHttpConsumer *consumer = NULL;
    HELPER_ASSERT_SUCCESS(player_http->create_consumer(consumer));
    HELPER_EXPECT_SUCCESS(ai58_publish_two_audio(source));

    SrsMessageArray msgs(32);
    int count = 0;
    HELPER_EXPECT_SUCCESS(consumer->dump_packets(&msgs, count));
    msgs.free(count);
    EXPECT_EQ(2, count) << "the HTTP player got no audio of the publisher";

    srs_freep(consumer);
    player_http = SrsSharedPtr<SrsHttpSource>();
    source->on_unpublish();
}

// The backend answers just before the HTTP client gives up.
VOID TEST(OriginHttpSourceCleanupTest, SlowForwardBackend_HttpPlayerGetsStream)
{
    ai58_republish_and_play(0, SRS_HTTP_CLIENT_TIMEOUT);
}

// The backend sends its answer in pieces, each within the HTTP client timeout, which bounds each read, not the whole
// request, so the answer takes longer than the idle time of an HTTP source.
VOID TEST(OriginHttpSourceCleanupTest, TricklingForwardBackend_HttpPlayerGetsStream)
{
    ai58_republish_and_play(0, SRS_HTTP_SOURCE_CLEANUP + SRS_UTIME_SECONDS);
}

// The encoder republishes just after the idle HTTP source is due for cleanup, before the cleanup timer runs, and the
// backend answers at once.
VOID TEST(OriginHttpSourceCleanupTest, RepublishAtIdleLimit_HttpPlayerGetsStream)
{
    ai58_republish_and_play(SRS_HTTP_SOURCE_CLEANUP + 400 * SRS_UTIME_MILLISECONDS, 0);
}
