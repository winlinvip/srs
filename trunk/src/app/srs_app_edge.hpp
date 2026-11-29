//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_APP_EDGE_HPP
#define SRS_APP_EDGE_HPP

#include <srs_core.hpp>

#include <srs_app_st.hpp>
#include <srs_app_stream_bridge.hpp>
#include <srs_core_autofree.hpp>
#include <srs_kernel_file.hpp>

#include <map>
#include <string>

class SrsStSocket;
class SrsRtmpServer;
class SrsRtmpSource;
class ISrsRequest;
class SrsPlayEdge;
class SrsPublishEdge;
class SrsRtmpClient;
class SrsRtmpCommonMessage;
class SrsMediaPacket;
class SrsMessageQueue;
class ISrsProtocolReadWriter;
class SrsKbps;
class ISrsLbRoundRobin;
class SrsTcpClient;
class SrsRtmpCommand;
class SrsHttpClient;
class ISrsHttpMessage;
class ISrsHttpResponseReader;
class SrsFlvDecoder;
class ISrsAppConfig;
class ISrsBasicRtmpClient;
class ISrsHttpClient;
class ISrsFileReader;
class ISrsFlvDecoder;
class ISrsRtmpSourceManager;
class ISrsRtmpSource;
class ISrsPlayEdge;
class ISrsPublishEdge;
class ISrsAppFactory;

enum SrsEdgeState {
    SrsEdgeStateInit = 0,

    SrsEdgeStatePlay = 100,
    SrsEdgeStateIngestConnected = 101,

    SrsEdgeStatePublish = 200,

    SrsEdgeStateIngestStopping = 300,
};

enum SrsEdgeUserState {
    SrsEdgeUserStateInit = 0,
    SrsEdgeUserStateReloading = 100,
};

class ISrsEdgeUpstream
{
public:
    ISrsEdgeUpstream();
    virtual ~ISrsEdgeUpstream();

public:
    virtual srs_error_t connect(ISrsRequest *r, ISrsLbRoundRobin *lb) = 0;
    virtual srs_error_t recv_message(SrsRtmpCommonMessage **pmsg) = 0;
    virtual srs_error_t decode_message(SrsRtmpCommonMessage *msg, SrsRtmpCommand **ppacket) = 0;
    virtual void close() = 0;

public:
    virtual void selected(std::string &server, int &port) = 0;
    virtual void set_recv_timeout(srs_utime_t tm) = 0;
    virtual void kbps_sample(const char *label, srs_utime_t age) = 0;
};

class SrsEdgeRtmpUpstream : public ISrsEdgeUpstream
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppConfig *config_;
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    // The tcUrl or RTMP URL of an RTMP 302 redirect; its host and port replace the origin.
    std::string redirect_;
    ISrsBasicRtmpClient *sdk_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    std::string selected_ip_;
    int selected_port_;

public:
    SrsEdgeRtmpUpstream(std::string r);
    virtual ~SrsEdgeRtmpUpstream();

public:
    virtual srs_error_t connect(ISrsRequest *r, ISrsLbRoundRobin *lb);
    virtual srs_error_t recv_message(SrsRtmpCommonMessage **pmsg);
    virtual srs_error_t decode_message(SrsRtmpCommonMessage *msg, SrsRtmpCommand **ppacket);
    virtual void close();

public:
    virtual void selected(std::string &server, int &port);
    virtual void set_recv_timeout(srs_utime_t tm);
    virtual void kbps_sample(const char *label, srs_utime_t age);
};

class SrsEdgeFlvUpstream : public ISrsEdgeUpstream
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppConfig *config_;
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    std::string schema_;
    ISrsHttpClient *sdk_;
    ISrsHttpMessage *hr_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsFileReader *reader_;
    ISrsFlvDecoder *decoder_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsRequest *req_;
    std::string selected_ip_;
    int selected_port_;

public:
    SrsEdgeFlvUpstream(std::string schema);
    virtual ~SrsEdgeFlvUpstream();

public:
    virtual srs_error_t connect(ISrsRequest *r, ISrsLbRoundRobin *lb);

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    virtual srs_error_t do_connect(ISrsRequest *r, ISrsLbRoundRobin *lb, int redirect_depth);

public:
    virtual srs_error_t recv_message(SrsRtmpCommonMessage **pmsg);
    virtual srs_error_t decode_message(SrsRtmpCommonMessage *msg, SrsRtmpCommand **ppacket);
    virtual void close();

public:
    virtual void selected(std::string &server, int &port);
    virtual void set_recv_timeout(srs_utime_t tm);
    virtual void kbps_sample(const char *label, srs_utime_t age);
};

class ISrsEdgeIngester
{
public:
    ISrsEdgeIngester();
    virtual ~ISrsEdgeIngester();

public:
    virtual srs_error_t initialize(SrsSharedPtr<SrsRtmpSource> s, ISrsPlayEdge *e, ISrsRequest *r) = 0;
    virtual srs_error_t start() = 0;
    virtual void stop() = 0;
};

class SrsEdgeIngester : public ISrsCoroutineHandler, public ISrsEdgeIngester
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppConfig *config_;
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    // A raw pointer, not a shared one, since the play edge that owns this object holds the source.
    ISrsRtmpSource *source_;
    // Whether the pull publishes the source, which it does in its coroutine, before it connects to the origin.
    bool published_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsPlayEdge *edge_;
    ISrsRequest *req_;
    ISrsCoroutine *trd_;
    ISrsLbRoundRobin *lb_;
    ISrsEdgeUpstream *upstream_;

public:
    SrsEdgeIngester();
    virtual ~SrsEdgeIngester();

public:
    virtual srs_error_t initialize(SrsSharedPtr<SrsRtmpSource> s, ISrsPlayEdge *e, ISrsRequest *r);
    virtual srs_error_t start();
    virtual void stop();

public:
    virtual srs_error_t cycle();

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    virtual srs_error_t do_cycle();

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    virtual srs_error_t ingest(std::string &redirect);
    virtual srs_error_t process_publish_message(SrsRtmpCommonMessage *msg, std::string &redirect);
};

class ISrsEdgeForwarder
{
public:
    ISrsEdgeForwarder();
    virtual ~ISrsEdgeForwarder();

public:
    virtual void set_queue_size(srs_utime_t queue_size) = 0;
    virtual srs_error_t initialize(ISrsPublishEdge *e, ISrsRequest *r) = 0;
    virtual srs_error_t start() = 0;
    virtual void stop() = 0;
    virtual srs_error_t proxy(SrsMediaPacket *msg) = 0;
};

class SrsEdgeForwarder : public ISrsCoroutineHandler, public ISrsEdgeForwarder
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppConfig *config_;
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsPublishEdge *edge_;
    ISrsRequest *req_;
    ISrsCoroutine *trd_;
    ISrsBasicRtmpClient *sdk_;
    ISrsLbRoundRobin *lb_;
    // One fd is read and written by one coroutine only. proxy() runs in the publish coroutine and
    // cycle() in the forward coroutine, so proxy() queues the messages for cycle() to send.
    SrsMessageQueue *queue_;
    int send_error_code_;

public:
    SrsEdgeForwarder();
    virtual ~SrsEdgeForwarder();

public:
    virtual void set_queue_size(srs_utime_t queue_size);

public:
    virtual srs_error_t initialize(ISrsPublishEdge *e, ISrsRequest *r);
    virtual srs_error_t start();
    virtual void stop();

public:
    virtual srs_error_t cycle();

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    virtual srs_error_t do_cycle();

public:
    virtual srs_error_t proxy(SrsMediaPacket *msg);
};

class ISrsPlayEdge
{
public:
    ISrsPlayEdge();
    virtual ~ISrsPlayEdge();

public:
    virtual srs_error_t on_ingest_play() = 0;
};

class SrsPlayEdge : public ISrsPlayEdge
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    SrsEdgeState state_;
    ISrsEdgeIngester *ingester_;
    // The players of every protocol that the pull serves.
    int nb_clients_;
    // Whether a publisher of this edge publishes the stream, so its players need no pull.
    bool local_publisher_;
    // The pull publishes to the source, which the edge keeps while it pulls.
    SrsSharedPtr<SrsRtmpSource> source_;
    ISrsRequest *req_;

public:
    SrsPlayEdge();
    virtual ~SrsPlayEdge();

public:
    // One req serves every player, with the auth of the latest: the edge does not trust its clients, so with
    // auth on, the origin validates them.
    virtual srs_error_t initialize(SrsSharedPtr<SrsRtmpSource> source, ISrsRequest *req);
    virtual void update_auth(ISrsRequest *req);
    // The first player starts the pull, and the last one stops it.
    virtual srs_error_t on_client_play();
    virtual void on_client_stop();
    virtual bool has_clients();
    // A local publisher stops the pull, and when it leaves while players remain, the pull starts again.
    virtual srs_error_t on_local_publish();
    virtual srs_error_t on_local_unpublish();
    virtual bool has_local_publisher();

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    void stop_pull();

public:
    virtual srs_error_t on_ingest_play();
};

// Pulls the stream of an edge vhost from its origin into its RTMP source while it has players of any protocol, such as
// RTMP and HTTP, and no publisher of this edge, by one play edge per stream. On an origin it does nothing.
class SrsEdgePuller : public ISrsStreamViewerHandler
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsAppConfig *config_;
    ISrsRtmpSourceManager *rtmp_sources_;
    ISrsAppFactory *app_factory_;

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    // The pull of each stream, by its URL, which its players of every protocol share.
    std::map<std::string, SrsPlayEdge *> edges_;

public:
    SrsEdgePuller();
    virtual ~SrsEdgePuller();

public:
    virtual srs_error_t on_viewer_start(ISrsRequest *r);
    virtual void on_viewer_stop(ISrsRequest *r);
    virtual srs_error_t on_local_publish(ISrsRequest *r);
    virtual void on_local_unpublish(ISrsRequest *r);

// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    srs_error_t fetch_or_create(ISrsRequest *r, SrsPlayEdge *&pedge, bool &created);
    void drop(std::string url, SrsPlayEdge *edge);
};

// Pushes the stream of a publisher on an edge vhost to its origin, as the RTMP source's bridge feeds it.
class ISrsPublishEdge
{
public:
    ISrsPublishEdge();
    virtual ~ISrsPublishEdge();

public:
    virtual void set_queue_size(srs_utime_t queue_size) = 0;
    virtual srs_error_t initialize(ISrsRequest *req) = 0;
    virtual srs_error_t on_client_publish() = 0;
    virtual srs_error_t on_proxy_publish(SrsMediaPacket *msg) = 0;
    virtual void on_proxy_unpublish() = 0;
};

class SrsPublishEdge : public ISrsPublishEdge
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    SrsEdgeState state_;
    ISrsEdgeForwarder *forwarder_;
    // A copy of the source's request at publish, which its players update while the push connects to the origins.
    ISrsRequest *req_;

public:
    SrsPublishEdge();
    virtual ~SrsPublishEdge();

public:
    virtual void set_queue_size(srs_utime_t queue_size);

public:
    virtual srs_error_t initialize(ISrsRequest *req);
    virtual srs_error_t on_client_publish();
    virtual srs_error_t on_proxy_publish(SrsMediaPacket *msg);
    virtual void on_proxy_unpublish();
};

// Reads an HTTP body, such as the FLV stream an edge pulls, as a file.
class ISrsHttpFileReader : public ISrsFileReader
{
public:
    ISrsHttpFileReader();
    virtual ~ISrsHttpFileReader();

public:
};

class SrsHttpFileReader : public ISrsHttpFileReader
{
// clang-format off
SRS_DECLARE_PRIVATE: // clang-format on
    ISrsHttpResponseReader *http_;
    SrsFileReader *file_reader_;

public:
    SrsHttpFileReader(ISrsHttpResponseReader *h);
    virtual ~SrsHttpFileReader();

public:
    virtual srs_error_t open(std::string file);
    virtual void close();

public:
    // TODO: FIXME: extract interface.
    virtual bool is_open();
    virtual int64_t tellg();
    virtual void skip(int64_t size);
    virtual int64_t seek2(int64_t offset);
    virtual int64_t filesize();

public:
    virtual srs_error_t read(void *buf, size_t count, ssize_t *pnread);
    virtual srs_error_t lseek(srs_off_t offset, int whence, srs_off_t *seeked);
};

#endif
