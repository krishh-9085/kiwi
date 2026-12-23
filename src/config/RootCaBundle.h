#pragma once

#include <ctype.h>
#include <string.h>

// Compact trusted root CA PEM bundles split by service family so mbedTLS
// parses only 3 Google/ISRG roots (4,421 B, kKiwiGoogleRootCas) or 8 Cloud/API
// roots (10,890 B, kKiwiCloudRootCas) per new TLS handshake. All 3 Google certs
// are also present in kKiwiCloudRootCas (8 unique CAs total); GCC does not merge
// separate const char[] arrays, kept intentionally separate so setCACert() avoids
// runtime String concatenation and skips parsing 5 extra CAs on Google handshakes.
extern const char kKiwiGoogleRootCas[];
extern const char kKiwiCloudRootCas[];

inline bool kiwiHostMatchesDomain(const char *host, const char *domain) {
  if (!host || !domain)
    return false;
  size_t hLen = strlen(host);
  size_t dLen = strlen(domain);
  if (hLen < dLen)
    return false;
  size_t off = hLen - dLen;
  if (off > 0 && host[off - 1] != '.')
    return false;
  for (size_t i = 0; i < dLen; i++) {
    if (tolower((unsigned char)host[off + i]) !=
        tolower((unsigned char)domain[i])) {
      return false;
    }
  }
  return true;
}

inline const char *kiwiRootCasForHost(const char *host) {
  if (kiwiHostMatchesDomain(host, "googleapis.com") ||
      kiwiHostMatchesDomain(host, "google.com") ||
      kiwiHostMatchesDomain(host, "gstatic.com") ||
      kiwiHostMatchesDomain(host, "googleusercontent.com") ||
      kiwiHostMatchesDomain(host, "firebaseio.com")) {
    return kKiwiGoogleRootCas;
  }
  return kKiwiCloudRootCas;
}
