#pragma once
#include "FakeHttpServer.h"

class FakeMinifluxServer : public FakeHttpServer {
public:
    FakeMinifluxServer();
    QString endpoint() const { return baseUrl() + "/reader"; }
    QString key = "synthetic-token";
    int user = 7;
    bool interrupted = false;
    bool omitStars = false;
    int conflict = 0;
    bool brokenUrl = false;
    bool omitFeed = false;
    int secondPages = 0;
    std::function<void()> onPage;
};
