// Temporary bench firmware for the classic Uno relay box.
#include <string.h>

struct Button {
  const char *name;
  uint8_t pin1;
  uint8_t pin2;
};

const Button buttons[] = {
  {"on", 4, 5}, {"off", 4, 6}, {"confirm", 7, 3},
  {"brightness_up", 4, 3}, {"brightness_down", 3, 8},
  {"temp_up", 7, 6}, {"temp_down", 7, 5}, {"cycle", 8, 5},
  {"nightlight", 6, 8}, {"group_a", 2, 3}, {"group_b", 2, 5},
  {"group_c", 2, 6}
};

char activeId[41];
uint32_t assertedAt;
uint32_t releasedAt;
bool settling;
uint16_t durationMs;
const uint16_t maxDurationMs = 15000;
char line[96];
uint8_t lineLength;
bool invalidLine;

void allLow() {
  for (uint8_t pin = 2; pin <= 8; ++pin) digitalWrite(pin, LOW);
}

void setup() {
  allLow();  // Preload the output latches before enabling the drivers.
  for (uint8_t pin = 2; pin <= 8; ++pin) pinMode(pin, OUTPUT);
  Serial.begin(115200);
}

void status() {
  if (activeId[0]) {
    Serial.print(F("BUSY "));
    Serial.print(activeId);
    Serial.print(' ');
  } else {
    Serial.print(F("IDLE "));
  }
  Serial.println(millis());
}

void releaseButton(bool timed) {
  allLow();
  releasedAt = millis();
  settling = true;
  Serial.print(F("RELEASE "));
  Serial.print(activeId);
  Serial.print(' ');
  Serial.print(releasedAt);
  Serial.println(timed ? F(" timer") : F(" stop"));
  activeId[0] = '\0';
}

bool validId(const char *id) {
  if (strlen(id) >= sizeof(activeId)) return false;
  for (; *id; ++id) {
    char c = *id;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  }
  return true;
}

uint16_t parseDuration(const char *value) {
  uint32_t ms = 0;
  for (; *value; ++value) {
    if (*value < '0' || *value > '9') return 0;
    ms = ms * 10 + (*value - '0');
    if (ms > maxDurationMs) return 0;
  }
  return ms;
}

void press(const char *id, const char *name, const char *duration) {
  if (activeId[0]) {
    Serial.println(F("ERR busy"));
    return;
  }
  if (!validId(id)) {
    Serial.println(F("ERR id"));
    return;
  }
  uint16_t ms = parseDuration(duration);
  if (!ms) {
    Serial.println(F("ERR duration"));
    return;
  }
  for (const Button &button : buttons) {
    if (strcmp(name, button.name) != 0) continue;
    if (settling) {
      Serial.println(F("ERR settling"));
      return;
    }
    strcpy(activeId, id);
    durationMs = ms;
    digitalWrite(button.pin1, HIGH);
    digitalWrite(button.pin2, HIGH);
    assertedAt = millis();
    Serial.print(F("ASSERT "));
    Serial.print(activeId);
    Serial.print(' ');
    Serial.println(assertedAt);
    return;
  }
  Serial.println(F("ERR button"));
}

void handleLine() {
  const char *sep = " \t";
  char *command = strtok(line, sep);
  if (!command) return;
  char *id = strtok(NULL, sep);
  if (strcmp(command, "PRESS") == 0) {
    char *button = strtok(NULL, sep);
    char *duration = strtok(NULL, sep);
    if (id && button && duration && !strtok(NULL, sep)) {
      press(id, button, duration);
      return;
    }
  } else if (!id) {
    if (strcmp(command, "HELLO") == 0) {
      Serial.println(F("READY relay_bench 1"));
      return;
    }
    if (strcmp(command, "STATUS") == 0) {
      status();
      return;
    }
    if (strcmp(command, "STOP") == 0) {
      if (activeId[0]) releaseButton(false);
      else status();
      return;
    }
  }
  Serial.println(F("ERR command"));
}

void loop() {
  if (settling && uint32_t(millis() - releasedAt) >= 50) settling = false;
  if (activeId[0] && uint32_t(millis() - assertedAt) >= durationMs)
    releaseButton(true);

  // Reserve room for a response before handling input. A flood of queries
  // must not block the timer on a full UART transmit buffer.
  if (!Serial.available() || Serial.availableForWrite() < 60) return;
  char c = Serial.read();
  if (c == '\n') {
    if (invalidLine) {
      Serial.println(F("ERR line"));
    } else {
      if (lineLength && line[lineLength - 1] == '\r') --lineLength;
      line[lineLength] = '\0';
      handleLine();
    }
    lineLength = 0;
    invalidLine = false;
  } else if ((c < ' ' && c != '\t' && c != '\r') || c > '~' ||
             lineLength == sizeof(line) - 1) {
    invalidLine = true;
  } else if (!invalidLine) {
    line[lineLength++] = c;
  }
}
