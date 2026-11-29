#include "curl_init.hpp"

#include <curl/curl.h>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {

bool ensureCurlInitialized() {
    static bool attempted = false;
    static bool ok = false;
    if (attempted)
        return ok;
    attempted = true;
    const CURLcode result = curl_global_init(CURL_GLOBAL_DEFAULT);
    ok = result == CURLE_OK;
    log_msg("[curl] global_init=%d ok=%d\n", static_cast<int>(result),
            ok ? 1 : 0);
    return ok;
}

} // namespace pipensx::bg
