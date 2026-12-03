#pragma once
#include "radar_scan.h"
#include <radar_commands.h>

class RadarService {
 public:
  static constexpr size_t ResultBytes = 640;  // the longest result, with its NUL
  bool begin(int ot1, int ot2, int tx);
  bool request(const RadarAction &action);
  bool busy() const { return busy_; }  // a request is waiting for its reply to be acknowledged
  void snapshot(RadarScan &scan);
  bool nextReport(RadarReport &report);
  const char *result();
  void acknowledge();

 private:
  static void worker(void *arg);
  void run();
  void route(bool ot2);

  int ot1_, ot2_, tx_;
  QueueHandle_t actions_ = nullptr, snapshots_ = nullptr, results_ = nullptr, reports_ = nullptr;
  bool busy_ = false;
  // Ownership passes to the loop through results_ and back through actions_.
  char response_[ResultBytes] = {};
};
