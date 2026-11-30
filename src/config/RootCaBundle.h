#pragma once

// Compact trusted root CA PEM bundle (~11 KB) for verified HTTPS requests
// across GitHub Releases OTA, Open-Meteo Weather, Groq, Google Gemini,
// Sarvam AI, and Fish Audio without bloating Flash with the full built-in bundle.
extern const char kKiwiTrustedRootCas[];
