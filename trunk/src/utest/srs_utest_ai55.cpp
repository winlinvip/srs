//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_utest_ai55.hpp>

#include <srs_app_rtmp_conn.hpp>
#include <srs_app_rtmp_source.hpp>
#include <srs_kernel_error.hpp>
#include <srs_protocol_rtmp_stack.hpp>
#include <srs_utest_ai15.hpp>
#include <srs_utest_ai32.hpp>
#include <srs_utest_ai38.hpp>
#include <srs_utest_ai53.hpp>
#include <srs_protocol_rtmp_msg_array.hpp>
#include <srs_utest_manual_coworkers.hpp>

MockEdgeIngesterForEdgePuller::MockEdgeIngesterForEdgePuller(MockAppFactoryForEdgePuller *pulls)
{
    pulls_ = pulls;
    source_ = NULL;
}

MockEdgeIngesterForEdgePuller::~MockEdgeIngesterForEdgePuller()
{
}

srs_error_t MockEdgeIngesterForEdgePuller::initialize(SrsSharedPtr<SrsRtmpSource> s, ISrsPlayEdge *e, ISrsRequest *r)
{
    source_ = s.get();
    return srs_success;
}

srs_error_t MockEdgeIngesterForEdgePuller::start()
{
    pulls_->nb_starts_++;
    return source_->on_publish_by(SrsStreamProtocolEdgePull);
}

void MockEdgeIngesterForEdgePuller::stop()
{
    pulls_->nb_stops_++;
    source_->on_unpublish();
}

MockEdgeForwarderForEdgePuller::MockEdgeForwarderForEdgePuller(MockAppFactoryForEdgePuller *pushes)
{
    pushes_ = pushes;
}

MockEdgeForwarderForEdgePuller::~MockEdgeForwarderForEdgePuller()
{
}

void MockEdgeForwarderForEdgePuller::set_queue_size(srs_utime_t queue_size)
{
}

srs_error_t MockEdgeForwarderForEdgePuller::initialize(ISrsPublishEdge *e, ISrsRequest *r)
{
    return srs_success;
}

srs_error_t MockEdgeForwarderForEdgePuller::start()
{
    pushes_->nb_pushes_++;
    return srs_error_copy(pushes_->push_error_);
}

void MockEdgeForwarderForEdgePuller::stop()
{
    pushes_->nb_push_stops_++;
}

srs_error_t MockEdgeForwarderForEdgePuller::proxy(SrsMediaPacket *msg)
{
    pushes_->nb_proxies_++;
    return srs_error_copy(pushes_->proxy_error_);
}

MockAppFactoryForEdgePuller::MockAppFactoryForEdgePuller()
{
    nb_starts_ = 0;
    nb_stops_ = 0;
    nb_pushes_ = 0;
    nb_push_stops_ = 0;
    nb_proxies_ = 0;
    push_error_ = srs_success;
    proxy_error_ = srs_success;
}

MockAppFactoryForEdgePuller::~MockAppFactoryForEdgePuller()
{
    srs_freep(push_error_);
    srs_freep(proxy_error_);
}

SrsPlayEdge *MockAppFactoryForEdgePuller::create_play_edge()
{
    SrsPlayEdge *edge = new SrsPlayEdge();
    srs_freep(edge->ingester_);
    edge->ingester_ = new MockEdgeIngesterForEdgePuller(this);
    return edge;
}

ISrsPublishEdge *MockAppFactoryForEdgePuller::create_publish_edge()
{
    SrsPublishEdge *edge = new SrsPublishEdge();
    srs_freep(edge->forwarder_);
    edge->forwarder_ = new MockEdgeForwarderForEdgePuller(this);
    return edge;
}

MockStreamViewerHandlerForRtmpSource::MockStreamViewerHandlerForRtmpSource()
{
    nb_starts_ = 0;
    nb_stops_ = 0;
    start_error_ = srs_success;
}

MockStreamViewerHandlerForRtmpSource::~MockStreamViewerHandlerForRtmpSource()
{
    srs_freep(start_error_);
}

srs_error_t MockStreamViewerHandlerForRtmpSource::on_viewer_start(ISrsRequest *r)
{
    nb_starts_++;
    return srs_error_copy(start_error_);
}

void MockStreamViewerHandlerForRtmpSource::on_viewer_stop(ISrsRequest *r)
{
    nb_stops_++;
}

srs_error_t MockStreamViewerHandlerForRtmpSource::on_local_publish(ISrsRequest *r)
{
    return srs_success;
}

void MockStreamViewerHandlerForRtmpSource::on_local_unpublish(ISrsRequest *r)
{
}

// One stream, live/livestream, whose RTMP source tells the edge puller about its players, as the server wires them.
class EdgePullUtestStream
{
public:
    MockAppConfigForStreamBridges config_;
    MockRtmpSourcesForStreamBridges rtmp_;
    MockRtcSourcesForStreamBridges rtc_;
    MockAppFactoryForEdgePuller pulls_;
    SrsEdgePuller puller_;
    MockSrsRequest req_;
    SrsSharedPtr<SrsRtmpSource> source_;

public:
    EdgePullUtestStream() : req_("__defaultVhost__", "live", "livestream")
    {
        rtmp_.config_ = &config_;
        rtmp_.rtc_sources_ = &rtc_;
        rtmp_.viewer_handler_ = &puller_;

        puller_.config_ = &config_;
        puller_.rtmp_sources_ = &rtmp_;
        puller_.app_factory_ = &pulls_;
    }

public:
    srs_error_t initialize()
    {
        return rtmp_.fetch_or_create(&req_, source_);
    }
};

// On an edge, the stream is pulled from the origin only while someone plays it. The first RTMP player starts the pull,
// which publishes the stream to the RTMP source, and a second one joins it; the pull stops when the last one leaves,
// and the next player starts a new one.
VOID TEST(EdgePullTest, RtmpPlayersStartAndStopPull)
{
    srs_error_t err;

    EdgePullUtestStream s;
    s.config_.edge_ = true;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *first = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(first));
    EXPECT_EQ(1, s.pulls_.nb_starts_);
    EXPECT_FALSE(s.source_->inactive());

    SrsRtmpConsumer *second = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(second));
    EXPECT_EQ(1, s.pulls_.nb_starts_);

    srs_freep(first);
    EXPECT_EQ(0, s.pulls_.nb_stops_);

    srs_freep(second);
    EXPECT_EQ(1, s.pulls_.nb_stops_);
    EXPECT_TRUE(s.source_->inactive());
    EXPECT_TRUE(s.puller_.edges_.empty());

    SrsRtmpConsumer *next = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(next));
    EXPECT_EQ(2, s.pulls_.nb_starts_);
    srs_freep(next);
    EXPECT_EQ(2, s.pulls_.nb_stops_);
}

// The pull publishes the edge stream, so its RTMP source stays while it is pulled. Once the last player leaves, the
// pull unpublishes it, and the source is freed after the cleanup delay, as any stream whose publisher left.
VOID TEST(EdgePullTest, PulledStreamDiesAfterLastPlayer)
{
    srs_error_t err;

    MockClockForPithyPrint clock;
    clock.now_ = 100 * SRS_UTIME_SECONDS;

    EdgePullUtestStream s;
    s.config_.edge_ = true;
    HELPER_ASSERT_SUCCESS(s.initialize());
    s.source_->clk_ = &clock;

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    clock.now_ += 10 * SRS_UTIME_SECONDS;
    EXPECT_FALSE(s.source_->stream_is_dead());

    srs_freep(consumer);
    EXPECT_FALSE(s.source_->stream_is_dead());
    clock.now_ += 3 * SRS_UTIME_SECONDS + 1;
    EXPECT_TRUE(s.source_->stream_is_dead());
}

// The RTMP source does not know the edge. On an edge vhost, with no viewer handler to pull the stream for it, a player
// plays it as on an origin, and nothing publishes it.
VOID TEST(EdgePullTest, EdgeRtmpSourceAlonePullsNothing)
{
    srs_error_t err;

    EdgePullUtestStream s;
    s.config_.edge_ = true;
    s.rtmp_.viewer_handler_ = NULL;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_TRUE(s.source_->inactive());
    srs_freep(consumer);
    EXPECT_EQ(0, s.pulls_.nb_starts_);
}

// The RTMP source tells its viewer handler about each RTMP player, on an origin too, since the handler decides what to
// do with them. A player the handler refuses does not play.
VOID TEST(EdgePullTest, RtmpSourceTellsViewerHandlerOnOrigin)
{
    srs_error_t err;

    MockStreamViewerHandlerForRtmpSource handler;
    EdgePullUtestStream s;
    s.rtmp_.viewer_handler_ = &handler;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_EQ(1, handler.nb_starts_);
    EXPECT_EQ(0, handler.nb_stops_);
    srs_freep(consumer);
    EXPECT_EQ(1, handler.nb_stops_);

    handler.start_error_ = srs_error_new(ERROR_RTMP_EDGE_PLAY_STATE, "state is stopping");
    SrsRtmpConsumer *refused = NULL;
    err = s.source_->create_consumer(refused);
    EXPECT_EQ(ERROR_RTMP_EDGE_PLAY_STATE, srs_error_code(err));
    srs_freep(err);
    EXPECT_TRUE(refused == NULL);
    EXPECT_TRUE(s.source_->consumers_.empty());
    EXPECT_EQ(1, handler.nb_stops_);
}

// An origin has no pull: the edge puller does nothing for the RTMP players of an origin vhost.
VOID TEST(EdgePullTest, OriginRtmpPlayersPullNothing)
{
    srs_error_t err;

    EdgePullUtestStream s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_TRUE(s.puller_.edges_.empty());
    srs_freep(consumer);
    EXPECT_EQ(0, s.pulls_.nb_starts_);
    EXPECT_EQ(0, s.pulls_.nb_stops_);
}


// An AAC sequence header and frame, as FLV tags.
static const uint8_t edge_aac_sh[] = {0xaf, 0x00, 0x12, 0x10};
static const uint8_t edge_aac_frame[] = {0xaf, 0x01, 0x21, 0x00};

// The audio message of an encoder, as its RTMP connection gets it.
static SrsRtmpCommonMessage *edge_audio(const uint8_t *data, int size, uint32_t timestamp)
{
    SrsRtmpCommonMessage *msg = new SrsRtmpCommonMessage();
    msg->header_.initialize_audio(size, timestamp, 1);
    msg->create_payload(size);
    memcpy(msg->payload(), data, size);
    return msg;
}

// The number of messages a player has in its queue, which it takes.
static int edge_queued(SrsRtmpConsumer *consumer)
{
    SrsMessageArray msgs(32);
    int count = 0;
    srs_error_t err = consumer->dump_packets(&msgs, count);
    EXPECT_TRUE(err == srs_success) << srs_error_desc(err);
    srs_freep(err);
    msgs.free(count);
    return count;
}

// The stream on an edge vhost, whose RTMP source pushes to the origin by a mock forwarder.
class EdgePublishUtestStream : public EdgePullUtestStream
{
public:
    EdgePublishUtestStream()
    {
        config_.edge_ = true;
        rtmp_.app_factory_ = &pulls_;
    }

public:
    srs_error_t send_audio(const uint8_t *data, int size, uint32_t timestamp)
    {
        SrsUniquePtr<SrsRtmpCommonMessage> msg(edge_audio(data, size, timestamp));
        return source_->on_audio(msg.get());
    }
};

// An encoder publishing live/livestream to the edge, through its connection.
class EdgePublishUtestEncoder : public EdgePublishUtestStream
{
public:
    MockAppConfigForRtmpConn conn_config_;
    SrsRtmpConn *conn_;

public:
    EdgePublishUtestEncoder()
    {
        conn_ = new SrsRtmpConn(new MockRtmpTransportForDoCycle(), "192.168.1.100", 1935);
        conn_->config_ = &conn_config_;
        conn_->assemble();
        conn_->info_->edge_ = true;
        conn_->info_->req_->vhost_ = "__defaultVhost__";
        conn_->info_->req_->app_ = "live";
        conn_->info_->req_->stream_ = "livestream";
    }
    virtual ~EdgePublishUtestEncoder()
    {
        srs_freep(conn_);
    }
};

// Only an RTMP publisher of an edge vhost pushes to the origin. The edge pull brings the stream from the origin, so it
// never pushes it back, an SRT or WebRTC publisher converts nothing on an edge, and an origin has nowhere to push.
VOID TEST(EdgePublishTest, TablePushesOnlyEdgeRtmpPublisherToOrigin)
{
    MockAppConfigForStreamBridges config;
    config.edge_ = true;

    SrsBridgeSwitches rtmp;
    rtmp.initialize(&config, SrsStreamProtocolRtmp, "__defaultVhost__");
    EXPECT_TRUE(rtmp.rtmp_to_origin_);

    SrsBridgeSwitches pull;
    pull.initialize(&config, SrsStreamProtocolEdgePull, "__defaultVhost__");
    EXPECT_FALSE(pull.rtmp_to_origin_);

    SrsBridgeSwitches srt;
    srt.initialize(&config, SrsStreamProtocolSrt, "__defaultVhost__");
    EXPECT_FALSE(srt.rtmp_to_origin_);

    SrsBridgeSwitches rtc;
    rtc.initialize(&config, SrsStreamProtocolRtc, "__defaultVhost__");
    EXPECT_FALSE(rtc.rtmp_to_origin_);

    config.edge_ = false;
    SrsBridgeSwitches origin;
    origin.initialize(&config, SrsStreamProtocolRtmp, "__defaultVhost__");
    EXPECT_FALSE(origin.rtmp_to_origin_);
}

// An encoder publishes to an edge as to an origin: its connection publishes the RTMP source, whose bridge pushes the
// stream to the origin while it publishes. When it leaves, the push stops and the source has no publisher.
VOID TEST(EdgePublishTest, EdgePublisherPublishesRtmpSourceAndPushesToOrigin)
{
    srs_error_t err;

    EdgePublishUtestEncoder e;
    HELPER_ASSERT_SUCCESS(e.initialize());

    HELPER_EXPECT_SUCCESS(e.conn_->acquire_publish(e.source_));
    EXPECT_FALSE(e.source_->inactive());
    EXPECT_EQ(1, e.pulls_.nb_pushes_);

    SrsUniquePtr<SrsRtmpCommonMessage> msg(edge_audio(edge_aac_sh, sizeof(edge_aac_sh), 0));
    HELPER_EXPECT_SUCCESS(e.conn_->process_publish_message(e.source_, msg.get()));
    EXPECT_EQ(1, e.pulls_.nb_proxies_);

    // The chunk size belongs to the encoder's own connection to the edge.
    SrsUniquePtr<SrsRtmpCommonMessage> chunk(mock_edge_message(RTMP_MSG_SetChunkSize, 4, 0x00));
    HELPER_EXPECT_SUCCESS(e.conn_->process_publish_message(e.source_, chunk.get()));
    EXPECT_EQ(1, e.pulls_.nb_proxies_);

    e.conn_->release_publish(e.source_);
    EXPECT_EQ(1, e.pulls_.nb_push_stops_);
    EXPECT_TRUE(e.source_->inactive());
    EXPECT_EQ(0, e.pulls_.nb_starts_);
}

// An encoder republishes on its connection to an edge, as FMLE does: each publish starts a new push to the origin.
VOID TEST(EdgePublishTest, RepublishOnEdgeConnectionPushesAgain)
{
    srs_error_t err;

    EdgePublishUtestEncoder e;
    HELPER_ASSERT_SUCCESS(e.initialize());

    HELPER_EXPECT_SUCCESS(e.conn_->acquire_publish(e.source_));
    e.conn_->release_publish(e.source_);
    HELPER_EXPECT_SUCCESS(e.conn_->acquire_publish(e.source_));
    e.conn_->release_publish(e.source_);

    EXPECT_EQ(2, e.pulls_.nb_pushes_);
    EXPECT_EQ(2, e.pulls_.nb_push_stops_);
    EXPECT_TRUE(e.source_->inactive());
}

// An origin that refuses the push, such as one whose stream is published already, refuses the edge's publisher, and
// the stream is left with no publisher for the next one.
VOID TEST(EdgePublishTest, OriginRefusalRefusesEdgePublisher)
{
    srs_error_t err;

    EdgePublishUtestEncoder e;
    HELPER_ASSERT_SUCCESS(e.initialize());
    e.pulls_.push_error_ = srs_error_new(ERROR_SYSTEM_STREAM_BUSY, "origin busy");

    err = e.conn_->acquire_publish(e.source_);
    EXPECT_EQ(ERROR_SYSTEM_STREAM_BUSY, srs_error_code(err));
    srs_freep(err);
    EXPECT_EQ(1, e.pulls_.nb_pushes_);

    e.conn_->release_publish(e.source_);
    EXPECT_TRUE(e.source_->inactive());
    EXPECT_TRUE(e.source_->can_publish());
}

// A push that fails, such as when the origin closes it, fails the message of the publisher, which disconnects it.
VOID TEST(EdgePublishTest, PushErrorDisconnectsEdgePublisher)
{
    srs_error_t err;

    EdgePublishUtestStream s;
    HELPER_ASSERT_SUCCESS(s.initialize());
    HELPER_EXPECT_SUCCESS(s.source_->on_publish());

    s.pulls_.proxy_error_ = srs_error_new(ERROR_SOCKET_WRITE, "origin gone");
    err = s.send_audio(edge_aac_sh, sizeof(edge_aac_sh), 0);
    EXPECT_EQ(ERROR_SOCKET_WRITE, srs_error_code(err));
    srs_freep(err);

    s.source_->on_unpublish();
}

// A player of a stream published on the same edge plays it there, with no pull from the origin.
VOID TEST(EdgePublishTest, EdgePlayerPlaysLocalStreamWithoutPull)
{
    srs_error_t err;

    EdgePublishUtestStream s;
    HELPER_ASSERT_SUCCESS(s.initialize());
    HELPER_EXPECT_SUCCESS(s.source_->on_publish());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_EQ(0, s.pulls_.nb_starts_);

    HELPER_EXPECT_SUCCESS(s.send_audio(edge_aac_sh, sizeof(edge_aac_sh), 0));
    HELPER_EXPECT_SUCCESS(s.send_audio(edge_aac_frame, sizeof(edge_aac_frame), 23));
    EXPECT_EQ(2, edge_queued(consumer));
    EXPECT_EQ(2, s.pulls_.nb_proxies_);

    srs_freep(consumer);
    EXPECT_EQ(0, s.pulls_.nb_stops_);
    s.source_->on_unpublish();
    EXPECT_EQ(0, s.pulls_.nb_starts_);
    EXPECT_TRUE(s.puller_.edges_.empty());
}

// The edge pull publishes the RTMP source too, but its stream comes from the origin: it never pushes it back.
VOID TEST(EdgePublishTest, EdgePullNeverPushesToOrigin)
{
    srs_error_t err;

    EdgePublishUtestStream s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_EQ(1, s.pulls_.nb_starts_);
    EXPECT_FALSE(s.source_->inactive());

    HELPER_EXPECT_SUCCESS(s.send_audio(edge_aac_sh, sizeof(edge_aac_sh), 0));
    EXPECT_EQ(1, edge_queued(consumer));
    EXPECT_EQ(0, s.pulls_.nb_pushes_);
    EXPECT_EQ(0, s.pulls_.nb_proxies_);

    srs_freep(consumer);
    EXPECT_EQ(1, s.pulls_.nb_stops_);
}

// A publisher of the edge arrives while the edge pulls the stream for its players: the local stream wins. The pull
// stops, the publisher publishes the RTMP source and pushes to the origin, and the players, which stay, get the local
// stream. When it leaves while players remain, the pull starts again for them; the last player stops it.
VOID TEST(EdgePublishTest, EdgePublisherReplacesPullUntilItLeaves)
{
    srs_error_t err;

    EdgePublishUtestStream s;
    HELPER_ASSERT_SUCCESS(s.initialize());

    SrsRtmpConsumer *consumer = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(consumer));
    EXPECT_EQ(1, s.pulls_.nb_starts_);
    EXPECT_FALSE(s.source_->can_publish_);

    EXPECT_TRUE(s.source_->can_publish());
    HELPER_EXPECT_SUCCESS(s.source_->on_publish());
    EXPECT_EQ(1, s.pulls_.nb_stops_);
    EXPECT_EQ(1, s.pulls_.nb_pushes_);
    EXPECT_FALSE(s.source_->can_publish());
    EXPECT_EQ(1, (int)s.source_->consumers_.size());

    HELPER_EXPECT_SUCCESS(s.send_audio(edge_aac_sh, sizeof(edge_aac_sh), 0));
    EXPECT_EQ(1, edge_queued(consumer));
    EXPECT_EQ(1, s.pulls_.nb_proxies_);

    // A second player joins the local stream, with no pull.
    SrsRtmpConsumer *second = NULL;
    HELPER_EXPECT_SUCCESS(s.source_->create_consumer(second));
    EXPECT_EQ(1, s.pulls_.nb_starts_);
    srs_freep(second);
    EXPECT_EQ(1, s.pulls_.nb_stops_);

    s.source_->on_unpublish();
    EXPECT_EQ(1, s.pulls_.nb_push_stops_);
    EXPECT_EQ(2, s.pulls_.nb_starts_);
    EXPECT_FALSE(s.source_->can_publish_);

    srs_freep(consumer);
    EXPECT_EQ(2, s.pulls_.nb_stops_);
    EXPECT_TRUE(s.source_->inactive());
    EXPECT_TRUE(s.puller_.edges_.empty());
}
