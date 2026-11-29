#pragma once

namespace pipensx::bg {

// curl_global_init() is deliberately deferred until a job actually needs the
// network. Doing it in __appInit() returned CURLE_FAILED_INIT (2) inside the
// sysmodule; after the console is fully up it succeeds. Idempotent.
bool ensureCurlInitialized();

} // namespace pipensx::bg
