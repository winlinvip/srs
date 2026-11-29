//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#ifndef SRS_UTEST_AI57_HPP
#define SRS_UTEST_AI57_HPP

#include <srs_utest.hpp>

#include <srs_utest_ai55.hpp>

class SrsHttpSourceManager;

// The push of an edge to its origin, whose connect to the origin takes a while: the HTTP sources' cleanup timer
// fires meanwhile, at a time past the cleanup delay of an HTTP source nobody played or published since.
class MockSlowEdgeForwarderForHttpSources : public MockEdgeForwarderForEdgePuller
{
public:
    SrsHttpSourceManager *http_sources_;
    srs_utime_t connect_time_;

public:
    MockSlowEdgeForwarderForHttpSources(MockAppFactoryForEdgePuller *pushes, SrsHttpSourceManager *http_sources, srs_utime_t connect_time);
    virtual ~MockSlowEdgeForwarderForHttpSources();

public:
    virtual srs_error_t start();
};

class MockSlowPushFactoryForHttpSources : public MockAppFactoryForEdgePuller
{
public:
    SrsHttpSourceManager *http_sources_;
    srs_utime_t connect_time_;

public:
    MockSlowPushFactoryForHttpSources();
    virtual ~MockSlowPushFactoryForHttpSources();

public:
    virtual ISrsPublishEdge *create_publish_edge();
};

#endif
