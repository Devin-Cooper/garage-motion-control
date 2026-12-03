#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The radio operations the owner needs. Every call returns at once; nothing waits.
// disabled() is false from startTx/startRx until the radio is back in DISABLED (the packet
// ended and END->DISABLE fired, or disable() completed). ended() says a packet ended since the
// last start; an operation cut short by disable() has not ended. crcOk() and rssi() are
// meaningful only after a completed reception.
struct RadioHw {
  void (*loadLight)();
  void (*loadLink)();
  void (*startTx)(const uint8_t *buffer);  // light: 204-byte body. link: buffer[0] is the length
  void (*startRx)(uint8_t *buffer);        // link only
  void (*disable)();
  bool (*disabled)();                      // radio fully disabled
  bool (*ended)();                         // packet end seen since the last start
  bool (*crcOk)();
  int8_t (*rssi)();
  bool (*crystalRunning)();
  bool (*clockStopped)();
  void (*startCrystal)();
  void (*powerReset)();
};

// Shares one radio between light frames and the link. Light work always wins: a frame begun
// while the radio is on the link aborts the link operation and is sent within SwitchBoundUs.
// The radio stays in the light configuration while the sequencer is busy, and returns to the
// link only when listening is enabled and the sequencer is idle. With listening never enabled
// and send() never called, the light side makes exactly the calls of the original driver.
// The owner has no clock: it uses the time given to the most recent poll(), which on the board is
// the fine clock (nrfFineMicros(), 30.5 us steps), never micros().
class RadioOwner {
 public:
  static constexpr uint32_t SwitchBoundUs = 2000, LinkDeadlineUs = 20000;
  // A disable still pending this long after light work asked for the radio is power-reset,
  // early enough that the frame still starts within SwitchBoundUs after a long loop pass.
  static constexpr uint32_t SwitchResetUs = 1500;
  // Reception armed this long without a packet is disabled and armed again (counted in rearms()),
  // so a receiver that stopped without a fault cannot stay deaf.
  static constexpr uint32_t ListenRearmUs = 1000000;
  enum class State : uint8_t { LinkIdle, Listening, Answering, ToLight, Light, ToLink };

  // lightRole is false on the secondary, which never loads the light configuration.
  // Never touches the hardware; the first configuration is loaded on first use.
  RadioOwner(RadioHw hw, bool lightRole)
      : hw_(hw), lightRole_(lightRole), state_(lightRole ? State::Light : State::LinkIdle) {
    memset(rx_, 0, sizeof(rx_));
    memset(tx_, 0, sizeof(tx_));
  }

  // Once per loop pass, before the control loop.
  void poll(uint32_t nowUs, bool sequencerIdle) {
    now_ = nowUs;
    sequencerIdle_ = sequencerIdle;
    load();
    switch (state_) {
      case State::Light:
        // Leave only once the last frame has finished; the disable clears its events.
        if (lightRole_ && listen_ && sequencerIdle && !pending_ && (!started_ || hw_.disabled())) {
          started_ = false;
          stop(State::ToLink);
        }
        return;
      case State::ToLight:
        advanceToLight();
        return;
      case State::LinkIdle:
      case State::Listening:
      case State::Answering:
      case State::ToLink:
        break;
    }
    // On the link, or on the way to it. The radio is deaf while the sequencer is busy.
    if (lightRole_ && !sequencerIdle) {
      toLight();
      return;
    }
    switch (state_) {
      case State::ToLink:
        if (hw_.disabled()) {
          if (config_ != Config::Link) {
            hw_.loadLink();
            config_ = Config::Link;
          }
          state_ = State::LinkIdle;
          idleStep();
        } else if (now_ - opStartUs_ >= LinkDeadlineUs) {
          linkReset(true);
        }
        return;
      case State::LinkIdle:
        idleStep();
        return;
      case State::Listening:
        // A stopped crystal discards the reception in progress.
        if (!crystalOk() || !listen_) {
          stop(State::ToLink);
          return;
        }
        if (hw_.disabled()) {
          // Capture the length and the CRC result with the packet, before anything else.
          if (hw_.ended()) {
            rxLength_ = rx_[0];
            rxCrc_ = hw_.crcOk();
            rxRssi_ = hw_.rssi();
            rxReady_ = true;
          }
          state_ = State::LinkIdle;
        } else if (now_ - opStartUs_ >= ListenRearmUs) {
          rearms_++;
          stop(State::ToLink);  // re-armed by idleStep once disabled; not a fault
        }
        return;
      case State::Answering:
        if (!crystalOk()) {
          stop(State::ToLink);
          return;
        }
        if (hw_.disabled()) {
          sendDone_ = hw_.ended();
          state_ = State::LinkIdle;
          idleStep();
        } else if (now_ - opStartUs_ >= LinkDeadlineUs) {
          linkReset(true);
        }
        return;
      case State::Light:
      case State::ToLight:
        return;
    }
  }

  // ---- Light side, wrapped into a RadioPort by the role file ----

  // Cannot be refused. On the link the frame is held while the radio switches.
  void beginFrame(const uint8_t *body) {
    load();
    switch (state_) {
      case State::Light:
        lightFrame(body);
        return;
      case State::LinkIdle:
      case State::Listening:
      case State::Answering:
      case State::ToLink:
      case State::ToLight:
        toLight();
        pending_ = body;
        if (!timing_) {
          timing_ = true;
          frameAskedUs_ = now_;
        }
        return;
    }
  }

  // Polled by the sequencer; also drives a held frame forward.
  bool frameDone() {
    switch (state_) {
      case State::Light:
        if (pending_) {
          if (!hw_.crystalRunning()) {
            if (hw_.clockStopped()) hw_.startCrystal();
            return false;
          }
          restarting_ = false;
          const uint8_t *body = pending_;
          pending_ = nullptr;
          startLight(body);
          return false;
        }
        return !started_ || hw_.disabled();
      case State::ToLight:
        advanceToLight();
        return false;
      case State::LinkIdle:
      case State::Listening:
      case State::Answering:
      case State::ToLink:
        return true;  // no light frame in progress
    }
    return true;
  }

  // The sequencer's watchdog. Restores the configuration of the side that owns the radio.
  void resetLight() {
    loaded_ = true;
    if (state_ == State::Light || state_ == State::ToLight) {
      hw_.powerReset();
      hw_.loadLight();
      config_ = Config::Light;
      state_ = State::Light;
      started_ = false;
      pending_ = nullptr;
      restarting_ = false;
      timing_ = false;
    } else {
      linkReset(false);
    }
  }

  // ---- Link side ----

  // Off by default. The primary turns it on once; the secondary arms only in its window.
  void listen(bool on) { listen_ = on; }

  // Copies the payload behind a length byte and transmits it. False unless on the link and free.
  bool send(const uint8_t *payload, uint8_t length) {
    if (!loaded_ || state_ != State::LinkIdle) return false;
    if (lightRole_ && !sequencerIdle_) return false;
    if (!hw_.crystalRunning()) return false;
    tx_[0] = length;
    memcpy(tx_ + 1, payload, length);
    sendDone_ = false;
    hw_.startTx(tx_);
    state_ = State::Answering;
    opStartUs_ = now_;
    return true;
  }

  // True once the last send has gone out whole; never for one that was aborted.
  // An answer cut off by light work reports false even if it had in fact just finished,
  // so the caller treats it as not sent.
  bool sendDone() const { return sendDone_; }

  // Hands out a received packet with a good hardware CRC, once. The payload points into the
  // owner's receive buffer and stays intact until release(), including across light work:
  // reception is never re-armed while a packet is held, so the owner returns to the link
  // configuration after a light sequence but does not listen again until release().
  // A CRC failure is counted and reception re-armed on the next poll.
  bool take(const uint8_t *&payload, uint8_t &length, int8_t &rssi) {
    if (!rxReady_) return false;
    rxReady_ = false;
    if (!rxCrc_) {
      crcRejects_++;
      return false;
    }
    held_ = true;
    payload = rx_ + 1;
    length = rxLength_;
    rssi = rxRssi_;
    return true;
  }

  // Done with the held packet; its bytes may be overwritten from now on. Reception is
  // re-armed on a later poll, once any answer has finished or been aborted.
  void release() { held_ = false; }

  State state() const { return state_; }
  uint32_t hfclkRestarts() const { return hfclkRestarts_; }
  uint32_t linkFaults() const { return linkFaults_; }
  uint32_t crcRejects() const { return crcRejects_; }
  uint32_t maxSwitchUs() const { return maxSwitchUs_; }
  uint32_t rearms() const { return rearms_; }

 private:
  enum class Config : uint8_t { None, Light, Link };

  void load() {
    if (loaded_) return;
    loaded_ = true;
    if (lightRole_) {
      hw_.loadLight();
      config_ = Config::Light;
      state_ = State::Light;
    } else {
      hw_.loadLink();
      config_ = Config::Link;
      state_ = State::LinkIdle;
    }
  }

  // Starts stopping the radio; a later pass waits for disabled().
  void stop(State next) {
    hw_.disable();
    state_ = next;
    opStartUs_ = now_;
  }

  // Abandons the link for light work: any answer is aborted and an untaken packet dropped.
  // A held packet stays held, and its bytes intact, until release().
  void toLight() {
    rxReady_ = false;
    if (state_ == State::ToLight) return;
    stop(State::ToLight);
  }

  // Waits for the link operation to stop, resetting the radio if it has not by SwitchResetUs.
  void advanceToLight() {
    if (!hw_.disabled()) {
      if (now_ - opStartUs_ < SwitchResetUs) return;
      hw_.powerReset();
      linkFaults_++;
    }
    hw_.loadLight();
    config_ = Config::Light;
    state_ = State::Light;
    started_ = false;
    if (pending_) {
      const uint8_t *body = pending_;
      pending_ = nullptr;
      lightFrame(body);
    }
  }

  // The original driver's beginFrame: without the crystal the frame would go out off
  // frequency, so restart it and hold the frame. One restart is counted per outage.
  void lightFrame(const uint8_t *body) {
    started_ = true;
    if (hw_.crystalRunning()) {
      restarting_ = false;
      startLight(body);
      return;
    }
    hw_.startCrystal();
    if (!restarting_) {
      restarting_ = true;
      hfclkRestarts_++;
    }
    pending_ = body;
  }

  void startLight(const uint8_t *body) {
    hw_.startTx(body);
    if (timing_) {
      timing_ = false;
      const uint32_t took = now_ - frameAskedUs_;
      if (took > maxSwitchUs_) maxSwitchUs_ = took;
    }
  }

  // Checks the crystal on a link pass; restarts it without waiting.
  bool crystalOk() {
    if (hw_.crystalRunning()) {
      restarting_ = false;
      return true;
    }
    if (!restarting_) {
      restarting_ = true;
      hfclkRestarts_++;
      hw_.startCrystal();
    } else if (hw_.clockStopped()) {
      hw_.startCrystal();
    }
    return false;
  }

  // Radio disabled on the link configuration: arm reception when wanted.
  void idleStep() {
    if (!crystalOk()) return;
    if (listen_ && !held_ && !rxReady_) {
      hw_.startRx(rx_);
      state_ = State::Listening;
      opStartUs_ = now_;
    }
  }

  void linkReset(bool fault) {
    hw_.powerReset();
    hw_.loadLink();
    config_ = Config::Link;
    state_ = State::LinkIdle;
    if (fault) linkFaults_++;
  }

  RadioHw hw_;
  bool lightRole_;
  State state_;
  Config config_ = Config::None;
  bool loaded_ = false;
  uint32_t now_ = 0;
  bool sequencerIdle_ = true;
  uint32_t opStartUs_ = 0;  // start of the current link operation or switch
  // Light side, as in the original driver
  bool started_ = false;              // a light frame was started since the last reset or switch
  const uint8_t *pending_ = nullptr;  // a frame held for the switch or the crystal
  bool restarting_ = false;           // the current crystal outage has been counted
  bool timing_ = false;               // a frame begun on the link has not yet been sent
  uint32_t frameAskedUs_ = 0;
  // Link side
  bool listen_ = false;
  bool held_ = false;     // taken and not yet released
  bool rxReady_ = false;  // received and not yet taken
  bool rxCrc_ = false;
  uint8_t rxLength_ = 0;
  int8_t rxRssi_ = 0;
  bool sendDone_ = false;
  alignas(4) uint8_t rx_[256];  // radio EasyDMA destination: length byte, then payload
  alignas(4) uint8_t tx_[256];  // radio EasyDMA source for the link
  // Counters
  uint32_t hfclkRestarts_ = 0;
  uint32_t linkFaults_ = 0;
  uint32_t crcRejects_ = 0;
  uint32_t maxSwitchUs_ = 0;
  uint32_t rearms_ = 0;
};
