#pragma once

#include <cstddef>
#include <string>

struct BrowserFetchOptions
{
    std::size_t max_response_bytes = 8 * 1024 * 1024;
    // Called between SDK calls, on the caller's thread. May pump toolbar and
    // cancellation events, but must not reenter document operations.
    bool (*keep_running)(void *) = nullptr;
    void *user_data = nullptr;
};

struct BrowserFetchResult
{
    // HTTP error pages are valid responses. ok describes transport/protocol
    // completion; inspect status_code before caching a resource.
    bool        ok = false;
    bool        cancelled = false;
    long long   error_code = 0;
    int         status_code = 0;
    std::string error;
    std::string final_url;
    std::string content_type;
    std::string charset;
    std::string body;
};

BrowserFetchResult browser_fetch_url(const std::string &input_url,
                                     const BrowserFetchOptions &options = BrowserFetchOptions());
