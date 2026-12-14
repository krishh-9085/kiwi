#pragma once

#include <string.h>

// Compact trusted root CA PEM bundles split by service family so mbedTLS
// parses only 3 Google/ISRG roots (~4.4 KB) or 6 Cloud/API roots (~8.4 KB)
// per new TLS handshake instead of parsing all 8 CAs every time.
extern const char kKiwiGoogleRootCas[];
extern const char kKiwiCloudRootCas[];

inline const char *kiwiRootCasForHost(const char *host) {
  if (host && (strstr(host, "google") || strstr(host, "gstatic") ||
               strstr(host, "firebase"))) {
    return kKiwiGoogleRootCas;
  }
  return kKiwiCloudRootCas;
}
