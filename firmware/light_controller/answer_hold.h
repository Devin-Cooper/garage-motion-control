#pragma once
// Holds the primary's one pending answer until the secondary's receiver is ready, and gives it
// up if it would start later than the answer deadline. Pure: the caller passes the fine clock
// (nrfFineMicros(), 30.5 us steps); micros() on this core steps by 976.6 us and is never used here.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

class AnswerHold {
 public:
  static constexpr uint32_t DelayUs = 1500, DeadlineUs = 10000;
  enum class Action : uint8_t { Wait, Send, Drop };

  // Stores one answer and the time its poll was taken. Replaces any answer already held.
  void hold(const uint8_t *answer, uint8_t length, uint32_t takenUs) {
    memcpy(data_, answer, length);
    length_ = length;
    takenUs_ = takenUs;
    holding_ = true;
  }

  bool holding() const { return holding_; }

  // Wait until DelayUs has passed since takenUs; Send from then until DeadlineUs; Drop at or after it.
  Action due(uint32_t nowUs) const {
    const uint32_t age = nowUs - takenUs_;
    if (age >= DeadlineUs) return Action::Drop;
    return age >= DelayUs ? Action::Send : Action::Wait;
  }

  const uint8_t *data() const { return data_; }
  uint8_t length() const { return length_; }

  void clear() {
    holding_ = false;
    length_ = 0;
  }

 private:
  uint8_t data_[255];
  uint8_t length_ = 0;
  uint32_t takenUs_ = 0;
  bool holding_ = false;
};
