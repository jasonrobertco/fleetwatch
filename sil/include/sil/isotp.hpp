#pragma once
// ISO-TP (ISO 15765-2) over classic CAN: 8-byte frames, normal addressing.
//
// One endpoint owns one direction pair: it sends on tx_id and receives on rx_id.
//   SF  0N <N bytes>                 N = 1..7
//   FF  1H LL <6 bytes>              12-bit length 8..4095 (no CAN FD escape)
//   CF  2S <7 bytes>                 S = sequence 1..15, then 0, 1, ... (wraps)
//   FC  3F BS STmin                  F: 0 clear to send, 1 wait, 2 overflow
// Every frame is sent with DLC 8 and 0x00 padding, which is what the Python
// fleetwatch.isotp.segment / build_flow_control produce, so bytes compare equal.
//
// Timers are driven by tick(now): N_Bs (sender waiting for flow control) and
// N_Cr (receiver waiting for the next consecutive frame) default to 1 s as in the
// standard. STmin is honoured by tick; with STmin 0 and BS 0 the whole message is
// queued at once. Protocol errors never throw: they are counted and recorded, the
// damaged message is dropped, and the stream of good ones continues.

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "sil/bus.hpp"
#include "sil/can_frame.hpp"

namespace sil {

enum class IsoTpError : std::uint8_t {
  WrongSequence,
  UnexpectedCf,
  Interrupted,  // a new SF/FF arrived while a message was in progress
  RxTimeout,    // N_Cr
  TxTimeout,    // N_Bs
  BadFrame,
  Overflow,     // the peer answered flow control with "overflow"
};

class IsoTpEndpoint {
 public:
  static constexpr std::size_t kMaxLen = 4095;

  struct Config {
    std::uint32_t tx_id = 0;
    std::uint32_t rx_id = 0;
    Nanos n_bs = 1'000'000'000;
    Nanos n_cr = 1'000'000'000;
    std::uint8_t block_size = 0;  // advertised in the flow control we send (0 = no limit)
    std::uint8_t st_min = 0;      // likewise (raw STmin byte)
  };
  using SendFn = std::function<void(const CanFrame&, Nanos now)>;
  using MessageFn = std::function<void(std::span<const std::uint8_t>, Nanos now)>;

  IsoTpEndpoint(Config config, SendFn send, MessageFn on_message)
      : c_(config), send_(std::move(send)), on_message_(std::move(on_message)) {}

  // Start sending one message. False if empty, longer than 4095, or a multi-frame
  // send is still in progress.
  bool send(std::span<const std::uint8_t> payload, Nanos now);
  void on_frame(const CanFrame& frame, Nanos now);  // frames with another id are ignored
  void tick(Nanos now);

  void abort_send();
  bool sending() const { return tx_state_ != TxState::Idle; }
  bool receiving() const { return rx_active_; }
  const std::vector<IsoTpError>& errors() const { return errors_; }
  std::size_t error_count(IsoTpError e) const;

 private:
  enum class TxState : std::uint8_t { Idle, WaitFc, SendingCf };

  void emit(std::uint8_t pci, std::span<const std::uint8_t> data, Nanos now);
  void send_fc(std::uint8_t status, Nanos now);
  void pump(Nanos now);
  void fail(IsoTpError e) { errors_.push_back(e); }
  void abort_rx(IsoTpError e);
  void handle_fc(const CanFrame& f, Nanos now);
  static Nanos decode_st_min(std::uint8_t raw);

  Config c_;
  SendFn send_;
  MessageFn on_message_;
  std::vector<IsoTpError> errors_;

  // Receive.
  bool rx_active_ = false;
  std::vector<std::uint8_t> rx_buf_;
  std::size_t rx_total_ = 0;
  std::uint8_t rx_next_seq_ = 0;
  Nanos rx_last_ = 0;
  unsigned rx_block_count_ = 0;

  // Send.
  TxState tx_state_ = TxState::Idle;
  std::vector<std::uint8_t> tx_buf_;
  std::size_t tx_off_ = 0;
  std::uint8_t tx_next_seq_ = 1;
  unsigned tx_block_left_ = 0;  // 0 = unlimited
  Nanos tx_st_min_ns_ = 0;
  Nanos tx_next_cf_ = 0;
  Nanos tx_deadline_ = 0;
};

}  // namespace sil
