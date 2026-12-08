#include "recorder/network/sync_service.h"

#include <ESP.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <algorithm>
#include <ctime>
#include <esp_wifi.h>
#include <mbedtls/sha256.h>
#include <vector>

#include "recorder/media/session_format.h"
#include "recorder/network/default_ca.h"
#include "recorder/network/remote_index.h"
#include "recorder/network/retry_policy.h"
#include "recorder/network/session_sync_policy.h"
#include "recorder/network/transport_policy.h"

namespace cardputer_recorder {
namespace {

constexpr std::uint32_t kWifiCandidateTimeoutMs = 8000;
constexpr std::uint32_t kWifiSelectionBudgetMs = 50000;
constexpr std::uint32_t kWifiScanTimeoutMs = 6500;
constexpr std::uint32_t kWifiRadioSettleMs = 150;
constexpr std::uint32_t kClockSyncTimeoutMs = 15000;
constexpr std::uint32_t kResponseTimeoutMs = 15000;
constexpr std::size_t kIoBufferSize = 4096;

struct Endpoint {
    String host;
    String basePath;
    std::uint16_t port = 443;
};

struct HttpResponse {
    int status = 0;
    String body;
};

struct Segment {
    String path;
    String id;
    String sha256;
    std::uint32_t bytes = 0;
};

bool containsControl(const String& value)
{
    for (std::size_t index = 0; index < value.length(); ++index) {
        const unsigned char character = value[index];
        if (character < 0x20 || character == 0x7f) {
            return true;
        }
    }
    return false;
}

bool parseEndpoint(const String& input, Endpoint& endpoint)
{
    constexpr const char* kScheme = "https://";
    if (!input.startsWith(kScheme) || input.length() > 192) {
        return false;
    }
    String remainder = input.substring(strlen(kScheme));
    const int slash = remainder.indexOf('/');
    String authority = slash < 0 ? remainder : remainder.substring(0, slash);
    endpoint.basePath = slash < 0 ? "" : remainder.substring(slash);
    while (endpoint.basePath.endsWith("/")) {
        endpoint.basePath.remove(endpoint.basePath.length() - 1);
    }
    if (authority.length() == 0 || authority.indexOf('@') >= 0 ||
        endpoint.basePath.indexOf("..") >= 0 ||
        containsControl(endpoint.basePath)) {
        return false;
    }
    for (std::size_t index = 0; index < endpoint.basePath.length(); ++index) {
        const char character = endpoint.basePath[index];
        if (!isAlphaNumeric(character) && character != '/' &&
            character != '-' && character != '_' && character != '.' &&
            character != '~') {
            return false;
        }
    }
    const int colon = authority.lastIndexOf(':');
    if (colon >= 0) {
        const String portText = authority.substring(colon + 1);
        if (portText.length() == 0 || portText.length() > 5) {
            return false;
        }
        std::uint32_t port = 0;
        for (std::size_t index = 0; index < portText.length(); ++index) {
            if (!isDigit(portText[index])) {
                return false;
            }
            port = port * 10U + static_cast<unsigned>(portText[index] - '0');
        }
        if (port == 0 || port > 65535) {
            return false;
        }
        endpoint.port = static_cast<std::uint16_t>(port);
        authority = authority.substring(0, colon);
    }
    if (authority.length() == 0) {
        return false;
    }
    for (std::size_t index = 0; index < authority.length(); ++index) {
        const char character = authority[index];
        if (!isAlphaNumeric(character) && character != '.' &&
            character != '-') {
            return false;
        }
    }
    endpoint.host = authority;
    return true;
}

bool writeAll(WiFiClientSecure& client, const std::uint8_t* data,
              std::size_t length, const std::atomic<bool>& canceled,
              std::size_t& totalWritten)
{
    std::size_t offset = 0;
    while (offset < length && !canceled.load(std::memory_order_acquire)) {
        const std::size_t written = client.write(data + offset,
                                                  length - offset);
        if (written == 0) {
            return false;
        }
        offset += written;
        totalWritten += written;
        taskYIELD();
    }
    return offset == length;
}

bool readResponse(WiFiClientSecure& client, HttpResponse& response,
                  const std::atomic<bool>& canceled)
{
    const unsigned long started = millis();
    while (client.available() == 0 && client.connected() &&
           millis() - started < kResponseTimeoutMs &&
           !canceled.load(std::memory_order_acquire)) {
        delay(10);
    }
    if (client.available() == 0 ||
        canceled.load(std::memory_order_acquire)) {
        return false;
    }
    String statusLine = client.readStringUntil('\n');
    statusLine.trim();
    const int firstSpace = statusLine.indexOf(' ');
    if (!statusLine.startsWith("HTTP/") || firstSpace < 0) {
        return false;
    }
    response.status = statusLine.substring(firstSpace + 1).toInt();
    int contentLength = -1;
    while (client.connected() || client.available() > 0) {
        String header = client.readStringUntil('\n');
        header.trim();
        if (header.length() == 0) {
            break;
        }
        if (header.startsWith("Content-Length:") ||
            header.startsWith("content-length:")) {
            contentLength = header.substring(header.indexOf(':') + 1).toInt();
        }
    }
    response.body = "";
    const unsigned long bodyStarted = millis();
    while (!canceled.load(std::memory_order_acquire) &&
           millis() - bodyStarted < kResponseTimeoutMs &&
           (contentLength < 0 ||
            response.body.length() < static_cast<std::size_t>(contentLength))) {
        while (client.available() > 0) {
            const int value = client.read();
            if (value < 0) {
                break;
            }
            if (response.body.length() < 2048) {
                response.body += static_cast<char>(value);
            }
        }
        if (!client.connected() && client.available() == 0) {
            break;
        }
        delay(2);
    }
    return !canceled.load(std::memory_order_acquire) && response.status > 0;
}

bool request(const Endpoint& endpoint, const String& caPem,
             const String& token, const char* method, const String& path,
             const char* contentType, const String* body, File* file,
             std::uint32_t fileBytes, const String* sha256,
             const std::atomic<bool>& canceled, HttpResponse& response)
{
    if (canceled.load(std::memory_order_acquire)) {
        return false;
    }
    const unsigned long requestStarted = millis();
    WiFiClientSecure client;
    client.setCACert(caPem.c_str());
    client.setHandshakeTimeout(kTlsHandshakeTimeoutSeconds);
    if (!client.connect(endpoint.host.c_str(), endpoint.port,
                        kTcpConnectTimeoutMs)) {
        char error[128] = {};
        const int errorCode = client.lastError(error, sizeof(error));
        Serial.printf(
            "[SYNC] tls_connect_failed code=%d detail=%s elapsed_ms=%lu "
            "heap=%u\n",
            errorCode, error[0] == '\0' ? "unavailable" : error,
            millis() - requestStarted, ESP.getFreeHeap());
        return false;
    }
    client.setTimeout(kSocketIoTimeoutSeconds);
    Serial.printf("[SYNC] tls_connected elapsed_ms=%lu heap=%u\n",
                  millis() - requestStarted, ESP.getFreeHeap());

    const String requestPath = endpoint.basePath + path;
    client.printf("%s %s HTTP/1.1\r\n", method, requestPath.c_str());
    client.printf("Host: %s:%u\r\n", endpoint.host.c_str(), endpoint.port);
    client.print("Authorization: Bearer ");
    client.print(token);
    client.print("\r\nConnection: close\r\n");
    if (contentType != nullptr) {
        client.print("Content-Type: ");
        client.print(contentType);
        client.print("\r\n");
    }
    if (sha256 != nullptr) {
        client.print("X-SHA256: ");
        client.print(*sha256);
        client.print("\r\n");
    }
    const std::uint32_t contentLength =
        file != nullptr ? fileBytes
                        : (body != nullptr ? body->length() : 0U);
    client.printf("Content-Length: %lu\r\n\r\n",
                  static_cast<unsigned long>(contentLength));

    bool sent = true;
    std::size_t bodyBytesSent = 0;
    if (file != nullptr) {
        std::uint8_t buffer[kIoBufferSize];
        while (file->available() > 0 && sent &&
               !canceled.load(std::memory_order_acquire)) {
            const std::size_t count = file->read(buffer, sizeof(buffer));
            sent = count > 0 &&
                   writeAll(client, buffer, count, canceled, bodyBytesSent);
        }
    } else if (body != nullptr && body->length() > 0) {
        sent = writeAll(
            client,
            reinterpret_cast<const std::uint8_t*>(body->c_str()),
            body->length(), canceled, bodyBytesSent);
    }
    if (!sent || canceled.load(std::memory_order_acquire)) {
        Serial.printf(
            "[SYNC] request_write_failed method=%s bytes=%u/%lu "
            "elapsed_ms=%lu heap=%u canceled=%u\n",
            method, static_cast<unsigned>(bodyBytesSent),
            static_cast<unsigned long>(contentLength),
            millis() - requestStarted, ESP.getFreeHeap(),
            canceled.load(std::memory_order_acquire) ? 1U : 0U);
        client.stop();
        return false;
    }
    const bool received = readResponse(client, response, canceled);
    Serial.printf(
        "[SYNC] http_result method=%s received=%u status=%d bytes=%u/%lu "
        "elapsed_ms=%lu heap=%u\n",
        method, received ? 1U : 0U, response.status,
        static_cast<unsigned>(bodyBytesSent),
        static_cast<unsigned long>(contentLength),
        millis() - requestStarted, ESP.getFreeHeap());
    client.stop();
    return received;
}

bool committed(const HttpResponse& response)
{
    String compact = response.body;
    compact.replace(" ", "");
    compact.replace("\r", "");
    compact.replace("\n", "");
    compact.replace("\t", "");
    return response.status == 200 &&
           compact.indexOf("\"committed\":true") >= 0;
}

String processingStatus(const String& body)
{
    const int key = body.indexOf("\"status\"");
    if (key < 0) {
        return "accepted";
    }
    const int colon = body.indexOf(':', key + 8);
    const int start = body.indexOf('"', colon + 1);
    const int end = start < 0 ? -1 : body.indexOf('"', start + 1);
    if (colon < 0 || start < 0 || end < 0 || end - start > 32) {
        return "accepted";
    }
    return body.substring(start + 1, end);
}

bool sha256File(File& file, const std::atomic<bool>& canceled,
                String& output)
{
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool success = mbedtls_sha256_starts_ret(&context, 0) == 0;
    std::uint8_t buffer[kIoBufferSize];
    while (success && file.available() > 0 &&
           !canceled.load(std::memory_order_acquire)) {
        const std::size_t count = file.read(buffer, sizeof(buffer));
        success = count > 0 &&
                  mbedtls_sha256_update_ret(&context, buffer, count) == 0;
        taskYIELD();
    }
    std::uint8_t digest[32];
    success = success && !canceled.load(std::memory_order_acquire) &&
              mbedtls_sha256_finish_ret(&context, digest) == 0;
    mbedtls_sha256_free(&context);
    if (!success) {
        return false;
    }
    char hex[65];
    for (std::size_t index = 0; index < sizeof(digest); ++index) {
        snprintf(hex + index * 2, 3, "%02x", digest[index]);
    }
    hex[64] = '\0';
    output = hex;
    return true;
}

String ackPath(const char* sessionId, const String& segmentId)
{
    return "/H" + String(sessionId) + "_" + segmentId + ".ACK";
}

String syncPath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".SYNC";
}

String transcriptPath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".STT";
}

String sendIntentPath(const char* sessionId)
{
    char path[kSessionPathCapacity];
    return makeSessionSendPath(sessionId, path, sizeof(path))
               ? String(path)
               : String();
}

String deletionPath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".DELETE";
}

String holdPath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".HOLD";
}

String remoteDeletePath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".RDEL";
}

String remoteGonePath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".RGONE";
}

String remoteIndexPath(const char* sessionId)
{
    return "/H" + String(sessionId) + ".REMOTE";
}

String compactJson(String body)
{
    body.replace(" ", "");
    body.replace("\r", "");
    body.replace("\n", "");
    body.replace("\t", "");
    return body;
}

bool ackMatches(StorageService& storage, const Segment& segment,
                const char* sessionId)
{
    File ack = storage.open(ackPath(sessionId, segment.id).c_str(), FILE_READ);
    if (!ack) {
        return false;
    }
    String hash = ack.readStringUntil(' ');
    String bytes = ack.readStringUntil('\n');
    ack.close();
    hash.trim();
    bytes.trim();
    return hash == segment.sha256 &&
           bytes.toInt() == static_cast<int>(segment.bytes);
}

bool writeSidecar(StorageService& storage, const String& path,
                  const String& contents)
{
    const String temporary = path + ".TMP";
    if (storage.exists(temporary.c_str())) {
        storage.remove(temporary.c_str());
    }
    File file = storage.open(temporary.c_str(), FILE_WRITE);
    if (!file || file.print(contents) != contents.length()) {
        if (file) {
            file.close();
        }
        return false;
    }
    file.flush();
    file.close();
    if (storage.exists(path.c_str())) {
        storage.remove(path.c_str());
    }
    return storage.rename(temporary.c_str(), path.c_str());
}

bool sidecarEquals(StorageService& storage, const String& path,
                   const String& expected)
{
    File file = storage.open(path.c_str(), FILE_READ);
    if (!file || file.size() != expected.length()) {
        if (file) file.close();
        return false;
    }
    String actual;
    actual.reserve(expected.length());
    while (file.available() > 0) {
        actual += static_cast<char>(file.read());
    }
    file.close();
    return actual == expected;
}

bool readCommittedManifest(StorageService& storage, const char* sessionId,
                           String& manifest, std::uint16_t& segmentCount)
{
    File file = storage.open(syncPath(sessionId).c_str(), FILE_READ);
    if (!file || file.size() < 40 || file.size() > 16384) {
        if (file) file.close();
        return false;
    }
    manifest = "";
    manifest.reserve(file.size());
    while (file.available() > 0) {
        manifest += static_cast<char>(file.read());
    }
    file.close();
    if (!manifest.startsWith("{\"segments\":[") ||
        !manifest.endsWith("}\n") ||
        manifest.indexOf("\"recovered\":") < 0) {
        return false;
    }
    segmentCount = 0;
    int offset = 0;
    while ((offset = manifest.indexOf("\"id\":\"", offset)) >= 0) {
        ++segmentCount;
        offset += 6;
    }
    return segmentCount > 0;
}

bool readCompletionMode(StorageService& storage, const char* sessionId,
                        bool& recovered)
{
    char marker[kSessionPathCapacity];
    if (!makeSessionMarkerPath(sessionId, true, marker, sizeof(marker))) {
        return false;
    }
    File file = storage.open(marker, FILE_READ);
    if (!file) {
        return false;
    }
    String mode = file.readStringUntil('\n');
    file.close();
    mode.trim();
    if (mode == "normal") {
        recovered = false;
        return true;
    }
    if (mode == "recovered") {
        recovered = true;
        return true;
    }
    return false;
}

bool removeIfPresent(StorageService& storage, const String& path)
{
    return !storage.exists(path.c_str()) || storage.remove(path.c_str());
}

void removeRemoteDeliverySidecars(StorageService& storage,
                                  const char* sessionId)
{
    removeIfPresent(storage, remoteDeletePath(sessionId));
    removeIfPresent(storage, transcriptPath(sessionId));
    removeIfPresent(storage, syncPath(sessionId));
    removeIfPresent(storage, sendIntentPath(sessionId));
    removeIfPresent(storage, holdPath(sessionId));
    removeIfPresent(storage, remoteIndexPath(sessionId));

    std::vector<String> acknowledgements;
    File root = storage.open("/", FILE_READ);
    if (root && root.isDirectory()) {
        File entry = root.openNextFile();
        const String prefix = "H" + String(sessionId) + "_";
        while (entry) {
            String name = entry.name();
            if (name.startsWith("/")) name.remove(0, 1);
            if (!entry.isDirectory() && name.startsWith(prefix) &&
                name.endsWith(".ACK")) {
                acknowledgements.push_back("/" + name);
            }
            entry.close();
            entry = root.openNextFile();
        }
        root.close();
    }
    for (const String& path : acknowledgements) {
        removeIfPresent(storage, path);
    }
}

bool markRemoteGone(StorageService& storage, const char* sessionId)
{
    if (!writeSidecar(storage, remoteGonePath(sessionId), "deleted\n")) {
        return false;
    }
    removeRemoteDeliverySidecars(storage, sessionId);
    return true;
}

}  // namespace

bool SyncService::begin(StorageService* storage)
{
    storage_ = storage;
    if (!preferences_.begin("hermes-rec", false)) {
        finish(SyncState::kError, "NVS unavailable");
        return false;
    }
    config_.ssid = preferences_.getString("ssid", "");
    config_.password = preferences_.getString("wifi_pass", "");
    config_.endpoint = preferences_.getString("endpoint",
                                              kDefaultHermesEndpoint);
    config_.token = preferences_.getString("token", "");
    config_.caPem = preferences_.getString("ca_pem",
                                           kDefaultHermesReceiverCa);

    if (!loadWifiProfiles(preferences_, wifiProfiles_)) {
        wifiProfiles_ = WifiProfiles{};
    }
    if (wifiProfiles_.empty() && config_.ssid.length() > 0) {
        WifiProfile legacy;
        legacy.ssid = config_.ssid.c_str();
        legacy.password = config_.password.c_str();
        legacy.secured = !legacy.password.empty();
        if (wifiProfiles_.upsert(legacy) != WifiProfileUpsertResult::kInvalid) {
            saveWifiProfiles(preferences_, wifiProfiles_);
        }
    }
    if (const WifiProfile* preferred = wifiProfiles_.at(0)) {
        config_.ssid = preferred->ssid.c_str();
        config_.password = preferred->password.c_str();
    }

    const std::uint64_t mac = ESP.getEfuseMac();
    char id[20];
    snprintf(id, sizeof(id), "CP%012llX",
             static_cast<unsigned long long>(mac));
    deviceId_ = id;
    setWifiSnapshot("", static_cast<std::uint8_t>(wifiProfiles_.size()));
    finish(isConfigured() ? SyncState::kIdle : SyncState::kUnconfigured,
           isConfigured() ? "ready" : "Wi-Fi/token required");
    return true;
}

void SyncService::service(bool appBusy)
{
    if (!active_.load(std::memory_order_acquire) &&
        !requested_.load(std::memory_order_acquire)) {
        const SyncState state = snapshot().state;
        if (state == SyncState::kError || state == SyncState::kNexara ||
            state == SyncState::kDeleting) {
            const unsigned long now = millis();
            if (nextRetryMs_ == 0) {
                const unsigned long delayMs =
                    (state == SyncState::kNexara ||
                     state == SyncState::kDeleting)
                        ? nexaraPollDelayMs()
                        : syncRetryDelayMs(retryAttempt_);
                nextRetryMs_ = now + delayMs;
                if (state == SyncState::kError && retryAttempt_ < 5) {
                    ++retryAttempt_;
                }
            } else if (static_cast<long>(now - nextRetryMs_) >= 0) {
                nextRetryMs_ = 0;
                requested_.store(true, std::memory_order_release);
            }
        } else {
            nextRetryMs_ = 0;
            retryAttempt_ = 0;
        }
    }
    if (!requested_.load(std::memory_order_acquire) || appBusy ||
        active_.load(std::memory_order_acquire)) {
        return;
    }
    if (!isConfigured() || storage_ == nullptr || !storage_->isMounted()) {
        requested_.store(false, std::memory_order_release);
        finish(!isConfigured() ? SyncState::kUnconfigured : SyncState::kAttention,
               !isConfigured() ? "Wi-Fi/token required" : "SD unavailable");
        return;
    }
    cancelRequested_.store(false, std::memory_order_release);
    requested_.store(false, std::memory_order_release);
    active_.store(true, std::memory_order_release);
    setProgress(SyncState::kWaiting, "", 0, 0, "starting upload");
    if (xTaskCreate(taskEntry, "hermes-sync", 16384, this, 1,
                    &taskHandle_) != pdPASS) {
        taskHandle_ = nullptr;
        active_.store(false, std::memory_order_release);
        finish(SyncState::kError, "upload task failed");
    }
}

void SyncService::requestSync()
{
    nextRetryMs_ = 0;
    retryAttempt_ = 0;
    refreshIndexRequested_.store(true, std::memory_order_release);
    requested_.store(true, std::memory_order_release);
    if (!active_.load(std::memory_order_acquire)) {
        setProgress(SyncState::kWaiting, "", 0, 0, "waiting for idle");
    }
}

bool SyncService::requestRemoteDelete(const String& sessionId)
{
    if (isActive() || storage_ == nullptr || !storage_->isMounted() ||
        !isSessionId(sessionId.c_str())) {
        return false;
    }
    const bool remoteGone = sidecarEquals(
        *storage_, remoteGonePath(sessionId.c_str()), "deleted\n");
    if (!remoteGone &&
        !writeSidecar(*storage_, remoteDeletePath(sessionId.c_str()),
                      "delete\n")) {
        return false;
    }
    nextRetryMs_ = 0;
    retryAttempt_ = 0;
    requested_.store(true, std::memory_order_release);
    setProgress(SyncState::kWaiting, sessionId.c_str(), 0, 0,
                "remote delete queued");
    return true;
}

void SyncService::cancel()
{
    requested_.store(false, std::memory_order_release);
    cancelRequested_.store(true, std::memory_order_release);
    // Tear down the radio through the supported Wi-Fi API. The network task
    // retains sole ownership of WiFiClientSecure and performs TLS cleanup.
    if (active_.load(std::memory_order_acquire)) {
        WiFi.disconnect(true, false);
    }
}

bool SyncService::waitForIdle(std::uint32_t timeoutMs)
{
    const unsigned long started = millis();
    while (active_.load(std::memory_order_acquire) &&
           millis() - started < timeoutMs) {
        delay(5);
    }
    return !active_.load(std::memory_order_acquire);
}

bool SyncService::isActive() const
{
    return active_.load(std::memory_order_acquire);
}

bool SyncService::isConfigured() const
{
    Endpoint endpoint;
    return !wifiProfiles_.empty() &&
           parseEndpoint(config_.endpoint, endpoint) &&
           config_.token.length() > 0 && config_.token.length() <= 512 &&
           !containsControl(config_.token) &&
           config_.caPem.startsWith("-----BEGIN CERTIFICATE-----") &&
           config_.caPem.indexOf("-----END CERTIFICATE-----") >= 0;
}

String SyncService::deviceId() const
{
    return deviceId_;
}

String SyncService::wifiSsid() const
{
    return config_.ssid;
}

String SyncService::connectedWifiSsid() const
{
    return snapshot().connectedWifiSsid;
}

std::uint8_t SyncService::wifiProfileCount() const
{
    return snapshot().wifiProfileCount;
}

bool SyncService::wifiProfile(const String& ssid, bool secured,
                              String& password) const
{
    const WifiProfile* profile = wifiProfiles_.findCompatible(
        std::string(ssid.c_str()), secured);
    if (profile == nullptr) return false;
    password = profile->password.c_str();
    return true;
}

bool SyncService::isKnownWifiSsid(const String& ssid) const
{
    return wifiProfiles_.find(std::string(ssid.c_str())) != nullptr;
}

SyncSnapshot SyncService::snapshot() const
{
    portENTER_CRITICAL(&mutex_);
    const SyncSnapshot copy = snapshot_;
    portEXIT_CRITICAL(&mutex_);
    return copy;
}

const char* SyncService::stateText() const
{
    switch (snapshot().state) {
        case SyncState::kUnconfigured: return "unconfigured";
        case SyncState::kIdle: return "idle";
        case SyncState::kWaiting: return "waiting";
        case SyncState::kConnecting: return "connecting";
        case SyncState::kScanning: return "scanning";
        case SyncState::kHashing: return "hashing";
        case SyncState::kUploading: return "uploading";
        case SyncState::kCompleting: return "completing";
        case SyncState::kDeleting: return "deleting";
        case SyncState::kNexara: return "nexara";
        case SyncState::kComplete: return "complete";
        case SyncState::kCanceled: return "canceled";
        case SyncState::kAttention: return "attention";
        default: return "error";
    }
}

bool SyncService::setWifiCredentials(const String& ssid,
                                     const String& password)
{
    if (isActive() || ssid.length() == 0 || ssid.length() > 32 ||
        (password.length() != 0 &&
         (password.length() < 8 || password.length() > 63)) ||
        containsControl(ssid) || containsControl(password)) {
        return false;
    }
    WifiProfiles updated = wifiProfiles_;
    const WifiProfile profile{std::string(ssid.c_str()),
                              std::string(password.c_str()),
                              password.length() > 0};
    const WifiProfileUpsertResult result = updated.upsert(profile);
    if (result == WifiProfileUpsertResult::kInvalid ||
        result == WifiProfileUpsertResult::kFull ||
        !saveWifiProfiles(preferences_, updated)) {
        return false;
    }
    // Keep the legacy pair for rollback to v1.3. The profiles blob is the
    // authoritative v1.4 store, so a legacy mirror failure cannot discard a
    // successfully saved profile.
    preferences_.putString("ssid", ssid);
    preferences_.putString("wifi_pass", password);
    wifiProfiles_ = updated;
    config_.ssid = ssid;
    config_.password = password;
    setWifiSnapshot(snapshot().connectedWifiSsid,
                    static_cast<std::uint8_t>(wifiProfiles_.size()));
    finish(isConfigured() ? SyncState::kIdle : SyncState::kUnconfigured,
           isConfigured() ? "ready" : "token required");
    return true;
}

bool SyncService::setEndpoint(const String& endpoint)
{
    Endpoint parsed;
    if (isActive() || !parseEndpoint(endpoint, parsed) ||
        containsControl(endpoint) ||
        preferences_.putString("endpoint", endpoint) != endpoint.length()) {
        return false;
    }
    config_.endpoint = endpoint;
    finish(isConfigured() ? SyncState::kIdle : SyncState::kUnconfigured,
           isConfigured() ? "ready" : "Wi-Fi/token required");
    return true;
}

bool SyncService::setToken(const String& token)
{
    if (isActive() || token.length() == 0 || token.length() > 512 ||
        containsControl(token) ||
        preferences_.putString("token", token) != token.length()) {
        return false;
    }
    config_.token = token;
    finish(isConfigured() ? SyncState::kIdle : SyncState::kUnconfigured,
           isConfigured() ? "ready" : "Wi-Fi required");
    return true;
}

bool SyncService::setCaPem(const String& pem)
{
    if (isActive() || pem.length() == 0 || pem.length() > 4096 ||
        !pem.startsWith("-----BEGIN CERTIFICATE-----") ||
        pem.indexOf("-----END CERTIFICATE-----") < 0 ||
        preferences_.putString("ca_pem", pem) != pem.length()) {
        return false;
    }
    config_.caPem = pem;
    finish(isConfigured() ? SyncState::kIdle : SyncState::kUnconfigured,
           isConfigured() ? "ready" : "Wi-Fi/token required");
    return true;
}

void SyncService::taskEntry(void* context)
{
    auto* self = static_cast<SyncService*>(context);
    self->run();
    self->setWifiSnapshot(
        "", static_cast<std::uint8_t>(self->wifiProfiles_.size()));
    self->taskHandle_ = nullptr;
    self->active_.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

void SyncService::run()
{
    const Config config = copyConfig();
    const WifiProfiles profiles = copyWifiProfiles();
    setWifiSnapshot("", static_cast<std::uint8_t>(profiles.size()));
    Endpoint endpoint;
    if (!parseEndpoint(config.endpoint, endpoint)) {
        finish(SyncState::kAttention, "invalid HTTPS endpoint");
        return;
    }

    setProgress(SyncState::kScanning, "", 0, 0,
                "finding completed sessions");
    std::vector<String> sessions;
    std::vector<String> remoteDeletes;
    bool malformedRemoteDelete = false;
    File root = storage_->open("/", FILE_READ);
    if (!root || !root.isDirectory()) {
        finish(SyncState::kAttention, "cannot read SD");
        return;
    }
    File entry = root.openNextFile();
    while (entry && !cancelRequested_.load(std::memory_order_acquire)) {
        char remoteDeleteSession[17] = {};
        if (!entry.isDirectory() &&
            parseSessionSidecarName(entry.name(), ".RDEL",
                                    remoteDeleteSession)) {
            const bool validIntent = sidecarEquals(
                *storage_, remoteDeletePath(remoteDeleteSession), "delete\n");
            const bool validGone = sidecarEquals(
                *storage_, remoteGonePath(remoteDeleteSession), "deleted\n");
            if (validIntent && !validGone) {
                remoteDeletes.emplace_back(remoteDeleteSession);
            } else if (!validIntent && !validGone) {
                malformedRemoteDelete = true;
            }
        }
        ManagedSessionFile parsed;
        if (!entry.isDirectory() &&
            parseManagedSessionFile(entry.name(), parsed) &&
            parsed.kind == SessionFileKind::kDone) {
            const bool transcriptComplete = sidecarEquals(
                *storage_, transcriptPath(parsed.sessionId), "complete\n");
            const bool sendIntent = sidecarEquals(
                *storage_, sendIntentPath(parsed.sessionId), "send\n");
            String committedManifest;
            std::uint16_t committedSegments = 0;
            const bool committed = readCommittedManifest(
                *storage_, parsed.sessionId, committedManifest,
                committedSegments);
            SessionSyncFacts facts;
            facts.completed = true;
            facts.held = storage_->exists(holdPath(parsed.sessionId).c_str());
            facts.manualSend = sendIntent;
            facts.committedManifest = committed;
            facts.transcriptComplete = transcriptComplete;
            facts.remoteDeleteRequested = storage_->exists(
                remoteDeletePath(parsed.sessionId).c_str());
            facts.remoteGone = storage_->exists(
                remoteGonePath(parsed.sessionId).c_str());
            if (!storage_->exists(deletionPath(parsed.sessionId).c_str()) &&
                sessionNeedsUpload(facts)) {
                sessions.emplace_back(parsed.sessionId);
            }
        }
        entry.close();
        entry = root.openNextFile();
    }
    root.close();
    if (cancelRequested_.load(std::memory_order_acquire)) {
        finish(SyncState::kCanceled, "recording has priority");
        return;
    }
    if (malformedRemoteDelete) {
        finish(SyncState::kAttention,
               "invalid remote delete request on SD");
        return;
    }
    std::sort(sessions.begin(), sessions.end());
    sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
    std::sort(remoteDeletes.begin(), remoteDeletes.end());
    remoteDeletes.erase(std::unique(remoteDeletes.begin(), remoteDeletes.end()),
                        remoteDeletes.end());
    const bool refreshRemoteIndex =
        refreshIndexRequested_.load(std::memory_order_acquire);
    if (sessions.empty() && remoteDeletes.empty() && !refreshRemoteIndex) {
        finish(SyncState::kComplete, "no completed sessions pending");
        return;
    }
    if (cancelRequested_.load(std::memory_order_acquire)) {
        finish(SyncState::kCanceled, "recording has priority");
        return;
    }

    setProgress(SyncState::kConnecting, "", 0, 0, "finding known Wi-Fi");
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    const unsigned long radioStarted = millis();
    while (millis() - radioStarted < kWifiRadioSettleMs &&
           !cancelRequested_.load(std::memory_order_acquire)) {
        delay(10);
    }
    std::vector<WifiNetworkCandidate> scanned;
    int scanCount = WIFI_SCAN_FAILED;
    if (!cancelRequested_.load(std::memory_order_acquire)) {
        scanCount = WiFi.scanNetworks(true, false);
        if (scanCount == WIFI_SCAN_RUNNING) {
            const unsigned long scanStarted = millis();
            do {
                delay(50);
                scanCount = WiFi.scanComplete();
            } while (scanCount == WIFI_SCAN_RUNNING &&
                     millis() - scanStarted < kWifiScanTimeoutMs &&
                     !cancelRequested_.load(std::memory_order_acquire));
        }
    }
    if (scanCount == WIFI_SCAN_RUNNING ||
        cancelRequested_.load(std::memory_order_acquire)) {
        esp_wifi_scan_stop();
        scanCount = WIFI_SCAN_FAILED;
    }
    if (scanCount > 0) {
        scanned.reserve(scanCount);
        for (int index = 0; index < scanCount; ++index) {
            scanned.push_back({std::string(WiFi.SSID(index).c_str()),
                               WiFi.RSSI(index),
                               WiFi.encryptionType(index) != WIFI_AUTH_OPEN});
        }
    }
    WiFi.scanDelete();

    const std::vector<std::size_t> ranked =
        rankWifiProfilesForScan(profiles, scanned, true);
    const unsigned long wifiStarted = millis();
    String connectedSsid;
    for (const std::size_t profileIndex : ranked) {
        if (cancelRequested_.load(std::memory_order_acquire) ||
            millis() - wifiStarted >= kWifiSelectionBudgetMs) {
            break;
        }
        const WifiProfile* profile = profiles.at(profileIndex);
        if (profile == nullptr) continue;
        WiFi.setMinSecurity(profile->secured ? WIFI_AUTH_WPA2_PSK
                                             : WIFI_AUTH_OPEN);
        WiFi.disconnect(false, false);
        if (profile->secured) {
            WiFi.begin(profile->ssid.c_str(), profile->password.c_str());
        } else {
            WiFi.begin(profile->ssid.c_str());
        }
        const unsigned long candidateStarted = millis();
        while (WiFi.status() != WL_CONNECTED &&
               millis() - candidateStarted < kWifiCandidateTimeoutMs &&
               millis() - wifiStarted < kWifiSelectionBudgetMs &&
               !cancelRequested_.load(std::memory_order_acquire)) {
            delay(100);
        }
        if (WiFi.status() == WL_CONNECTED) {
            connectedSsid = profile->ssid.c_str();
            break;
        }
    }
    if (cancelRequested_.load(std::memory_order_acquire)) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        finish(SyncState::kCanceled, "recording has priority");
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        finish(SyncState::kError, "Wi-Fi connection failed");
        return;
    }
    setWifiSnapshot(connectedSsid.c_str(),
                    static_cast<std::uint8_t>(profiles.size()));

    setProgress(SyncState::kConnecting, "", 0, 0, "setting secure clock");
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    const unsigned long clockStarted = millis();
    while (time(nullptr) < 1704067200 &&
           millis() - clockStarted < kClockSyncTimeoutMs &&
           !cancelRequested_.load(std::memory_order_acquire)) {
        delay(100);
    }
    if (time(nullptr) < 1704067200) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        finish(cancelRequested_.load(std::memory_order_acquire)
                   ? SyncState::kCanceled : SyncState::kError,
               cancelRequested_.load(std::memory_order_acquire)
                   ? "recording has priority" : "secure clock unavailable");
        return;
    }
    Serial.printf("[SYNC] secure_clock epoch=%lld heap=%u pending=%u\n",
                  static_cast<long long>(time(nullptr)), ESP.getFreeHeap(),
                  static_cast<unsigned>(sessions.size() +
                                        remoteDeletes.size()));

    std::uint16_t sessionsCompleted = 0;
    bool remoteDeletePending = false;
    for (const String& session : remoteDeletes) {
        if (cancelRequested_.load(std::memory_order_acquire)) break;
        setProgress(SyncState::kDeleting, session.c_str(), 0, 0,
                    "deleting from Hermes");
        const String sessionPath = "/v1/sessions/" + deviceId_ + "/" +
                                   session;
        HttpResponse response;
        const bool received = request(
            endpoint, config.caPem, config.token, "DELETE", sessionPath,
            nullptr, nullptr, nullptr, 0, nullptr, cancelRequested_, response);
        if (!received) {
            if (cancelRequested_.load(std::memory_order_acquire)) break;
            finish(SyncState::kError, "remote delete failed");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        const String compact = compactJson(response.body);
        if (responseConfirmsRemoteGone(response.status, compact.c_str())) {
            if (!markRemoteGone(*storage_, session.c_str())) {
                finish(SyncState::kAttention,
                       "cannot save remote delete status");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            continue;
        }
        if (responseSaysRemoteDeletePending(response.status,
                                            compact.c_str())) {
            remoteDeletePending = true;
            continue;
        }
        const bool permanent = response.status >= 400 &&
                               response.status < 500 &&
                               response.status != 408 &&
                               response.status != 429;
        finish(permanent ? SyncState::kAttention : SyncState::kError,
               "remote delete rejected");
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        return;
    }

    bool processingPending = false;
    String lastProcessingStatus;
    String lastProcessingSession;
    std::uint16_t lastAcknowledged = 0;
    std::uint16_t lastTotal = 0;
    for (const String& session : sessions) {
        if (cancelRequested_.load(std::memory_order_acquire)) {
            break;
        }
        String acceptedManifest;
        std::uint16_t acceptedSegments = 0;
        if (readCommittedManifest(*storage_, session.c_str(),
                                  acceptedManifest, acceptedSegments)) {
            setProgress(SyncState::kNexara, session.c_str(),
                        acceptedSegments, acceptedSegments,
                        "checking Nexara");
            const String sessionPath = "/v1/sessions/" + deviceId_ + "/" +
                                       session;
            HttpResponse response;
            if (!request(endpoint, config.caPem, config.token, "GET",
                         sessionPath, nullptr, nullptr, nullptr, 0, nullptr,
                         cancelRequested_, response) || response.status != 200) {
                if (cancelRequested_.load(std::memory_order_acquire)) break;
                if (response.status == 410) {
                    if (!markRemoteGone(*storage_, session.c_str())) {
                        finish(SyncState::kAttention,
                               "cannot save remote delete status");
                        WiFi.disconnect(true);
                        WiFi.mode(WIFI_OFF);
                        return;
                    }
                    continue;
                }
                const bool permanent = response.status >= 400 &&
                                       response.status < 500 &&
                                       response.status != 408 &&
                                       response.status != 429;
                finish(permanent ? SyncState::kAttention : SyncState::kError,
                       "session status failed");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            const String status = processingStatus(response.body);
            if (status == "failed" || status == "uncertain") {
                setProgress(
                    SyncState::kAttention, session.c_str(), acceptedSegments,
                    acceptedSegments,
                    status == "failed"
                        ? "Nexara failed; server retained input"
                        : "Nexara state uncertain; inspect server");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            if (status == "complete") {
                if (!writeSidecar(*storage_, transcriptPath(session.c_str()),
                                  "complete\n")) {
                    finish(SyncState::kAttention,
                           "cannot save transcript status");
                    WiFi.disconnect(true);
                    WiFi.mode(WIFI_OFF);
                    return;
                }
            } else {
                processingPending = true;
                lastProcessingStatus = status;
                lastProcessingSession = session;
                lastAcknowledged = acceptedSegments;
                lastTotal = acceptedSegments;
            }
            ++sessionsCompleted;
            continue;
        }
        bool recovered = false;
        if (!readCompletionMode(*storage_, session.c_str(), recovered)) {
            finish(SyncState::kAttention, "invalid DONE marker");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }

        std::vector<Segment> segments;
        root = storage_->open("/", FILE_READ);
        entry = root.openNextFile();
        while (entry && !cancelRequested_.load(std::memory_order_acquire)) {
            ManagedSessionFile parsed;
            if (!entry.isDirectory() &&
                parseManagedSessionFile(entry.name(), parsed) &&
                parsed.kind == SessionFileKind::kWav &&
                session == parsed.sessionId) {
                Segment segment;
                segment.path = entry.name();
                if (!segment.path.startsWith("/")) {
                    segment.path = "/" + segment.path;
                }
                segment.id = parsed.segmentId;
                segment.bytes = static_cast<std::uint32_t>(entry.size());
                segments.push_back(segment);
            }
            entry.close();
            entry = root.openNextFile();
        }
        root.close();
        std::sort(segments.begin(), segments.end(),
                  [](const Segment& left, const Segment& right) {
                      return left.id < right.id;
                  });
        if (segments.empty()) {
            finish(SyncState::kAttention, "DONE session has no WAV segments");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        for (std::size_t index = 0; index < segments.size(); ++index) {
            if (segments[index].id.toInt() != static_cast<int>(index + 1)) {
                finish(SyncState::kAttention, "session segment gap");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
        }

        std::uint16_t acknowledged = 0;
        bool serverGone = false;
        for (Segment& segment : segments) {
            setProgress(SyncState::kHashing, session.c_str(), acknowledged,
                        segments.size(), segment.id.c_str());
            File wav = storage_->open(segment.path.c_str(), FILE_READ);
            if (!wav || segment.bytes < 44 ||
                !sha256File(wav, cancelRequested_, segment.sha256)) {
                if (wav) wav.close();
                if (cancelRequested_.load(std::memory_order_acquire)) break;
                finish(SyncState::kAttention, "cannot hash WAV");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            wav.close();
            if (ackMatches(*storage_, segment, session.c_str())) {
                ++acknowledged;
                continue;
            }

            setProgress(SyncState::kUploading, session.c_str(), acknowledged,
                        segments.size(), segment.id.c_str());
            wav = storage_->open(segment.path.c_str(), FILE_READ);
            HttpResponse response;
            const String path = "/v1/segments/" + deviceId_ + "/" +
                                session + "/" + segment.id;
            const bool uploaded = wav &&
                request(endpoint, config.caPem, config.token, "PUT", path,
                        "audio/wav", nullptr, &wav, segment.bytes,
                        &segment.sha256, cancelRequested_, response);
            if (wav) wav.close();
            if (!uploaded || !committed(response)) {
                if (cancelRequested_.load(std::memory_order_acquire)) break;
                if (response.status == 410) {
                    if (!markRemoteGone(*storage_, session.c_str())) {
                        finish(SyncState::kAttention,
                               "cannot save remote delete status");
                        WiFi.disconnect(true);
                        WiFi.mode(WIFI_OFF);
                        return;
                    }
                    serverGone = true;
                    break;
                }
                const bool permanent = response.status >= 400 &&
                                       response.status < 500 &&
                                       response.status != 408 &&
                                       response.status != 429;
                finish(permanent ? SyncState::kAttention : SyncState::kError,
                       response.status == 409 ? "server segment conflict"
                                              : "segment upload failed");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            const String ack = segment.sha256 + " " +
                               String(static_cast<unsigned long>(segment.bytes)) +
                               "\n";
            if (!writeSidecar(*storage_,
                              ackPath(session.c_str(), segment.id), ack)) {
                finish(SyncState::kAttention, "cannot save upload ACK");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            ++acknowledged;
        }
        if (cancelRequested_.load(std::memory_order_acquire)) {
            break;
        }
        if (serverGone) continue;

        String manifest = "{\"segments\":[";
        for (std::size_t index = 0; index < segments.size(); ++index) {
            if (index > 0) manifest += ',';
            manifest += "{\"id\":\"" + segments[index].id +
                        "\",\"sha256\":\"" + segments[index].sha256 +
                        "\",\"bytes\":" +
                        String(static_cast<unsigned long>(segments[index].bytes)) +
                        "}";
        }
        manifest += recovered ? "],\"recovered\":true}"
                              : "],\"recovered\":false}";
        const String committedManifest = manifest + "\n";
        const String sessionPath = "/v1/sessions/" + deviceId_ + "/" + session;
        HttpResponse response;
        if (!sidecarEquals(*storage_, syncPath(session.c_str()),
                           committedManifest)) {
            setProgress(SyncState::kCompleting, session.c_str(), acknowledged,
                        segments.size(), "committing session");
            const String completePath = sessionPath + "/complete";
            if (!request(endpoint, config.caPem, config.token, "POST",
                         completePath, "application/json", &manifest, nullptr,
                         0, nullptr, cancelRequested_, response) ||
                !committed(response)) {
                if (cancelRequested_.load(std::memory_order_acquire)) break;
                if (response.status == 410) {
                    if (!markRemoteGone(*storage_, session.c_str())) {
                        finish(SyncState::kAttention,
                               "cannot save remote delete status");
                        WiFi.disconnect(true);
                        WiFi.mode(WIFI_OFF);
                        return;
                    }
                    continue;
                }
                const bool permanent = response.status >= 400 &&
                                       response.status < 500 &&
                                       response.status != 408 &&
                                       response.status != 429;
                finish(permanent ? SyncState::kAttention : SyncState::kError,
                       "session completion failed");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            if (!writeSidecar(*storage_, syncPath(session.c_str()),
                              committedManifest)) {
                finish(SyncState::kAttention, "cannot save session ACK");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
        }

        setProgress(SyncState::kNexara, session.c_str(), acknowledged,
                    segments.size(), "checking Nexara");
        response = {};
        if (!request(endpoint, config.caPem, config.token, "GET", sessionPath,
                     nullptr, nullptr, nullptr, 0, nullptr, cancelRequested_,
                     response) || response.status != 200) {
            if (cancelRequested_.load(std::memory_order_acquire)) break;
            if (response.status == 410) {
                if (!markRemoteGone(*storage_, session.c_str())) {
                    finish(SyncState::kAttention,
                           "cannot save remote delete status");
                    WiFi.disconnect(true);
                    WiFi.mode(WIFI_OFF);
                    return;
                }
                continue;
            }
            const bool permanent = response.status >= 400 &&
                                   response.status < 500 &&
                                   response.status != 408 &&
                                   response.status != 429;
            finish(permanent ? SyncState::kAttention : SyncState::kError,
                   "session status failed");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        const String status = processingStatus(response.body);
        setProgress(SyncState::kNexara, session.c_str(), acknowledged,
                    segments.size(), status.c_str());
        if (status == "failed") {
            setProgress(SyncState::kAttention, session.c_str(), acknowledged,
                        segments.size(), "Nexara failed; server retained input");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        if (status == "uncertain") {
            setProgress(SyncState::kAttention, session.c_str(), acknowledged,
                        segments.size(), "Nexara state uncertain; inspect server");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        if (status != "complete") {
            processingPending = true;
            lastProcessingStatus = status;
            lastProcessingSession = session;
            lastAcknowledged = acknowledged;
            lastTotal = segments.size();
        } else if (!writeSidecar(*storage_, transcriptPath(session.c_str()),
                                 "complete\n")) {
            finish(SyncState::kAttention, "cannot save transcript status");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        ++sessionsCompleted;
    }

    bool remoteIndexLimited = false;
    if (!cancelRequested_.load(std::memory_order_acquire) &&
        refreshRemoteIndex) {
        std::vector<String> refreshedIds;
        std::string cursor;
        bool terminalPage = false;
        bool boundedSnapshot = false;
        for (std::uint8_t pageNumber = 0; pageNumber < 4; ++pageNumber) {
            setProgress(SyncState::kScanning, "", pageNumber, 4,
                        "refreshing Hermes meetings");
            String path = "/v1/devices/" + deviceId_ + "/sessions-index";
            if (!cursor.empty()) {
                path += "?after=" + String(cursor.c_str());
            }
            HttpResponse response;
            if (!request(endpoint, config.caPem, config.token, "GET", path,
                         nullptr, nullptr, nullptr, 0, nullptr,
                         cancelRequested_, response) || response.status != 200) {
                if (cancelRequested_.load(std::memory_order_acquire)) break;
                const bool permanent = response.status >= 400 &&
                                       response.status < 500 &&
                                       response.status != 408 &&
                                       response.status != 429;
                finish(permanent ? SyncState::kAttention : SyncState::kError,
                       "Hermes meeting list failed");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            RemoteIndexPage page;
            if (!parseRemoteIndex(response.body.c_str(),
                                  response.body.length(), page, cursor)) {
                finish(SyncState::kAttention,
                       "invalid Hermes meeting list");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            for (std::size_t index = 0; index < page.count; ++index) {
                const RemoteMeetingInfo& info = page.meetings[index];
                const std::string metadata = encodeRemoteMetadata(info);
                if (metadata.empty() ||
                    !writeSidecar(*storage_,
                                  remoteIndexPath(info.sessionId.c_str()),
                                  String(metadata.c_str()))) {
                    finish(SyncState::kAttention,
                           "cannot cache Hermes meeting list");
                    WiFi.disconnect(true);
                    WiFi.mode(WIFI_OFF);
                    return;
                }
                refreshedIds.emplace_back(info.sessionId.c_str());
            }
            if (page.nextCursor.empty()) {
                terminalPage = true;
                break;
            }
            cursor = page.nextCursor;
            boundedSnapshot = pageNumber == 3;
        }

        if (terminalPage) {
            std::vector<String> staleRemoteFiles;
            File cacheRoot = storage_->open("/", FILE_READ);
            if (!cacheRoot || !cacheRoot.isDirectory()) {
                if (cacheRoot) cacheRoot.close();
                finish(SyncState::kAttention,
                       "cannot scan Hermes meeting cache");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
            File cacheEntry = cacheRoot.openNextFile();
            while (cacheEntry) {
                char cachedSession[17] = {};
                if (!cacheEntry.isDirectory() &&
                    parseSessionSidecarName(cacheEntry.name(), ".REMOTE",
                                            cachedSession) &&
                    std::find(refreshedIds.begin(), refreshedIds.end(),
                              String(cachedSession)) == refreshedIds.end()) {
                    staleRemoteFiles.push_back(remoteIndexPath(cachedSession));
                }
                cacheEntry.close();
                cacheEntry = cacheRoot.openNextFile();
            }
            cacheRoot.close();
            for (const String& path : staleRemoteFiles) {
                if (!removeIfPresent(*storage_, path)) {
                    finish(SyncState::kAttention,
                           "cannot reconcile Hermes meeting cache");
                    WiFi.disconnect(true);
                    WiFi.mode(WIFI_OFF);
                    return;
                }
            }
            if (!removeIfPresent(*storage_, kRemoteIndexLimitMarkerPath)) {
                finish(SyncState::kAttention,
                       "cannot clear Hermes cache limit");
                WiFi.disconnect(true);
                WiFi.mode(WIFI_OFF);
                return;
            }
        } else if (boundedSnapshot &&
                   !writeSidecar(*storage_, kRemoteIndexLimitMarkerPath,
                                 kRemoteIndexLimitMarkerContents)) {
            finish(SyncState::kAttention,
                   "cannot save Hermes cache limit");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            return;
        }
        if (terminalPage || boundedSnapshot) {
            refreshIndexRequested_.store(false, std::memory_order_release);
        }
        remoteIndexLimited = boundedSnapshot;
    }

    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    if (cancelRequested_.load(std::memory_order_acquire)) {
        finish(SyncState::kCanceled, "recording has priority");
    } else if (remoteDeletePending) {
        finish(SyncState::kDeleting, "Hermes deletion in progress");
    } else if (processingPending) {
        setProgress(SyncState::kNexara, lastProcessingSession.c_str(),
                    lastAcknowledged, lastTotal,
                    lastProcessingStatus.c_str());
    } else {
        char detail[64];
        if (remoteIndexLimited) {
            snprintf(detail, sizeof(detail),
                     "Only first 64 Hermes meetings cached");
        } else {
            snprintf(detail, sizeof(detail), "%u session(s) delivered",
                     static_cast<unsigned>(sessionsCompleted));
        }
        finish(SyncState::kComplete, detail);
    }
}

void SyncService::finish(SyncState state, const char* detail)
{
    setProgress(state, "", 0, 0, detail);
}

void SyncService::setProgress(SyncState state, const char* session,
                              std::uint16_t acknowledged,
                              std::uint16_t total, const char* detail)
{
    portENTER_CRITICAL(&mutex_);
    snapshot_.state = state;
    snapshot_.acknowledged = acknowledged;
    snapshot_.total = total;
    snprintf(snapshot_.sessionId, sizeof(snapshot_.sessionId), "%s",
             session == nullptr ? "" : session);
    snprintf(snapshot_.detail, sizeof(snapshot_.detail), "%s",
             detail == nullptr ? "" : detail);
    portEXIT_CRITICAL(&mutex_);
}

SyncService::Config SyncService::copyConfig() const
{
    return config_;
}

WifiProfiles SyncService::copyWifiProfiles() const
{
    return wifiProfiles_;
}

void SyncService::setWifiSnapshot(const char* ssid,
                                  std::uint8_t profileCount)
{
    portENTER_CRITICAL(&mutex_);
    snprintf(snapshot_.connectedWifiSsid,
             sizeof(snapshot_.connectedWifiSsid), "%s",
             ssid == nullptr ? "" : ssid);
    snapshot_.wifiProfileCount = profileCount;
    portEXIT_CRITICAL(&mutex_);
}

}  // namespace cardputer_recorder
