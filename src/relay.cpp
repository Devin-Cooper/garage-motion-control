#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <cJSON.h>
#include <sys/time.h>

#include "relay.h"

namespace {
constexpr size_t MaxSettings = 4096;
constexpr size_t BatchSize = 12;
constexpr time_t MinimumClock = 1735689600;
struct Sample {
  uint32_t sequence;
  int64_t epochMs;
  char csv[145];
};
struct Result {
  char id[33];
  char message[600];
};

String ssid, password, url, ca, token;
QueueHandle_t samples, commands, results;
char bootId[17];
uint32_t sequence;
enum class Link { Unconfigured, Connecting, Relay, Online };
std::atomic<Link> linkState{Link::Unconfigured};

bool loadSettings(const char *json, bool apply) {
  cJSON *root = cJSON_Parse(json);
  if (!root) {
    return false;
  }
  struct Field {
    const char *name;
    String &value;
    size_t minLength;
    size_t maxLength;
  };
  const Field fields[] = {
      {"ssid", ssid, 1, 32}, {"password", password, 0, 64}, {"url", url, 12, 120},
      {"ca", ca, 32, 2500}, {"token", token, 64, 64}
  };
  bool valid = true;
  for (const auto &field : fields) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, field.name);
    const char *value = cJSON_IsString(item) ? item->valuestring : nullptr;
    if (!value || strlen(value) < field.minLength || strlen(value) > field.maxLength) {
      valid = false;
    }
  }
  if (valid) {
    const char *endpoint = cJSON_GetObjectItemCaseSensitive(root, "url")->valuestring;
    const char *key = cJSON_GetObjectItemCaseSensitive(root, "token")->valuestring;
    valid = strncmp(endpoint, "https://", 8) == 0 &&
            strspn(key, "0123456789abcdef") == 64;
  }
  if (valid && apply) {
    for (const auto &field : fields) {
      field.value = cJSON_GetObjectItemCaseSensitive(root, field.name)->valuestring;
    }
  }
  cJSON_Delete(root);
  return valid;
}

bool decodeCommand(String &response, RelayCommand &command) {
  response.trim();
  const int length = response.length();
  if (length < 34 || length >= 33 + sizeof(command.action) || response[32] != ' ' ||
      strspn(response.c_str(), "0123456789abcdef") != 32) {
    return false;
  }
  memcpy(command.id, response.c_str(), 32);
  command.id[32] = '\0';
  strlcpy(command.action, response.c_str() + 33, sizeof(command.action));
  return true;
}

void relayTask(void *) {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), password.c_str());
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  WiFiClientSecure tls;
  tls.setCACert(ca.c_str());
  tls.setHandshakeTimeout(5);
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(4000);
  http.setReuse(true);

  // Retain the batch through failed exchanges. The receiver deduplicates by boot and sequence.
  Sample pending[BatchSize];
  size_t count = 0;
  bool waitingForResult = false;
  Result lastResult{};
  String payload;
  payload.reserve(3400);
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      linkState = Link::Connecting;
    } else {
      Result result;
      if (waitingForResult && xQueueReceive(results, &result, 0) == pdTRUE) {
        lastResult = result;
        waitingForResult = false;
      }
      while (count < BatchSize && xQueueReceive(samples, &pending[count], 0) == pdTRUE) {
        ++count;
      }
      payload = "";
      if (lastResult.message[0]) {
        payload += "result ";
        payload += lastResult.id;
        payload += ' ';
        payload += lastResult.message;
        payload += '\n';
      }
      for (size_t i = 0; i < count; ++i) {
        char prefix[64];
        snprintf(prefix, sizeof(prefix), "%s,%lu,%lld,", bootId,
                 static_cast<unsigned long>(pending[i].sequence),
                 static_cast<long long>(pending[i].epochMs));
        payload += prefix;
        payload += pending[i].csv;
        payload += '\n';
      }
      int status = -1;
      if (http.begin(tls, url)) {
        http.addHeader("Content-Type", "text/plain");
        http.addHeader("Authorization", String("Bearer ") + token);
        if (payload.isEmpty()) {
          http.addHeader("Content-Length", "0");
        }
        status = http.POST(payload);
        // Responses are emitted by the authenticated relay and bounded by the command format.
        if (status == 200) {
          auto response = http.getString();
          RelayCommand command;
          count = 0;
          if (!waitingForResult && decodeCommand(response, command) &&
              strcmp(command.id, lastResult.id) != 0 &&
              xQueueSend(commands, &command, 0) == pdTRUE) {
            waitingForResult = true;
          }
          if (!waitingForResult && response.isEmpty()) {
            // The relay accepted the result. Remember its ID in case a reply is retried.
            lastResult.message[0] = '\0';
          }
        }
        http.end();
      }
      linkState = status == 200 ? Link::Online : Link::Relay;
    }
    const bool catchingUp = linkState == Link::Online && uxQueueMessagesWaiting(samples) >= BatchSize;
    vTaskDelay(pdMS_TO_TICKS(catchingUp ? 250 : 1500));
  }
}
}

void startRelay() {
  Preferences storage;
  if (!storage.begin("garage-relay", true)) {
    return;
  }
  const String settings = storage.getString("settings");
  storage.end();
  if (!loadSettings(settings.c_str(), true)) {
    return;
  }
  snprintf(bootId, sizeof(bootId), "%08lx%08lx", static_cast<unsigned long>(esp_random()),
           static_cast<unsigned long>(esp_random()));
  samples = xQueueCreate(160, sizeof(Sample));
  commands = xQueueCreate(1, sizeof(RelayCommand));
  results = xQueueCreate(1, sizeof(Result));
  if (samples && commands && results &&
      xTaskCreate(relayTask, "garage-relay", 10240, nullptr, 1, nullptr) == pdPASS) {
    linkState = Link::Connecting;
  }
}

void pollProvisioning() {
  static char buffer[MaxSettings + 1];
  static size_t length = 0;
  static bool overflow = false;
  for (size_t i = 0; i < 256 && Serial.available(); ++i) {
    const char byte = Serial.read();
    if (byte == '\r') {
      continue;
    }
    if (byte != '\n') {
      if (length < MaxSettings) {
        buffer[length++] = byte;
      } else {
        overflow = true;
      }
      continue;
    }
    buffer[length] = '\0';
    if (!overflow && strncmp(buffer, "PROVISION ", 10) == 0) {
      // Validate without modifying strings owned by the running relay task.
      Preferences storage;
      const bool saved = loadSettings(buffer + 10, false) && storage.begin("garage-relay", false) &&
          storage.putString("settings", buffer + 10) == length - 10;
      storage.end();
      Serial.println(saved ? "PROVISION OK" : "PROVISION ERROR");
      Serial.flush();
      if (saved) {
        ESP.restart();
      }
    }
    length = 0;
    overflow = false;
  }
}

void recordForRelay(const char *csv) {
  if (linkState == Link::Unconfigured) {
    return;
  }
  timeval now{};
  gettimeofday(&now, nullptr);
  Sample sample{};
  sample.sequence = ++sequence;
  sample.epochMs = now.tv_sec >= MinimumClock ? static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_usec / 1000 : 0;
  strlcpy(sample.csv, csv, sizeof(sample.csv));
  xQueueSend(samples, &sample, 0);
}

bool nextRelayCommand(RelayCommand &command) {
  return commands && xQueueReceive(commands, &command, 0) == pdTRUE;
}

void finishRelayCommand(const RelayCommand &command, const char *message) {
  Result result{};
  strlcpy(result.id, command.id, sizeof(result.id));
  strlcpy(result.message, message, sizeof(result.message));
  xQueueOverwrite(results, &result);
}

const char *relayStatus() {
  switch (linkState.load()) {
    case Link::Unconfigured: return "USB only";
    case Link::Connecting: return "WiFi connecting";
    case Link::Relay: return "Relay offline";
    case Link::Online: return "Relay online";
  }
  return "";
}
