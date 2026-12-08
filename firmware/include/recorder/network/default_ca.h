#pragma once

// Public TLS trust anchor template for the Hermes recorder receiver.
// REPLACE THIS with your own CA certificate PEM.
// Generate with: openssl req -x509 -newkey ec:<(openssl ecparam -name prime256v1) -keyout ca-key.pem -out ca-cert.pem -days 3650 -nodes -subj "/CN=recorder-ca"
// Then paste the ca-cert.pem content here (including BEGIN/END lines).
namespace cardputer_recorder {

constexpr char kDefaultHermesReceiverCa[] = R"PEM(-----BEGIN CERTIFICATE-----
REPLACE_WITH_YOUR_CA_CERTIFICATE_PEM
-----END CERTIFICATE-----
)PEM";

// Default endpoint template - REPLACE with your receiver HTTPS URL
// Format: https://your-host:port (no path, no trailing slash)
constexpr char kDefaultHermesEndpoint[] =
    "https://YOUR_RECEIVER_HOST:8443";

}  // namespace cardputer_recorder