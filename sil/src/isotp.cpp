#include "sil/isotp.hpp"

#include <algorithm>

namespace sil {

namespace {
constexpr std::uint8_t kSF = 0, kFF = 1, kCF = 2, kFC = 3;
}

std::size_t IsoTpEndpoint::error_count(IsoTpError e) const {
  return static_cast<std::size_t>(std::count(errors_.begin(), errors_.end(), e));
}

void IsoTpEndpoint::emit(std::uint8_t pci, std::span<const std::uint8_t> data, Nanos now) {
  CanFrame f;
  f.id = c_.tx_id;
  f.dlc = 8;
  f.data.fill(0x00);
  f.data[0] = pci;
  for (std::size_t i = 0; i < data.size() && i + 1 < 8; ++i) f.data[i + 1] = data[i];
  send_(f, now);
}

void IsoTpEndpoint::send_fc(std::uint8_t status, Nanos now) {
  CanFrame f;
  f.id = c_.tx_id;
  f.dlc = 8;
  f.data.fill(0x00);
  f.data[0] = static_cast<std::uint8_t>((kFC << 4) | status);
  f.data[1] = c_.block_size;
  f.data[2] = c_.st_min;
  send_(f, now);
}

bool IsoTpEndpoint::send(std::span<const std::uint8_t> payload, Nanos now) {
  if (payload.empty() || payload.size() > kMaxLen || sending()) return false;
  const std::size_t n = payload.size();
  if (n <= 7) {
    emit(static_cast<std::uint8_t>((kSF << 4) | n), payload, now);
    return true;
  }
  // First frame: 12-bit length split over the PCI byte and the next one, then 6 data bytes.
  std::vector<std::uint8_t> body;
  body.push_back(static_cast<std::uint8_t>(n & 0xFF));
  body.insert(body.end(), payload.begin(), payload.begin() + 6);
  emit(static_cast<std::uint8_t>((kFF << 4) | (n >> 8)), body, now);
  tx_buf_.assign(payload.begin(), payload.end());
  tx_off_ = 6;
  tx_next_seq_ = 1;
  tx_state_ = TxState::WaitFc;
  tx_deadline_ = now + c_.n_bs;
  return true;
}

void IsoTpEndpoint::abort_send() {
  tx_state_ = TxState::Idle;
  tx_buf_.clear();
}

Nanos IsoTpEndpoint::decode_st_min(std::uint8_t raw) {
  if (raw <= 0x7F) return static_cast<Nanos>(raw) * 1'000'000;
  if (raw >= 0xF1 && raw <= 0xF9) return static_cast<Nanos>(raw - 0xF0) * 100'000;
  return 127'000'000;  // reserved values: the standard says treat as the maximum
}

void IsoTpEndpoint::pump(Nanos now) {
  while (tx_state_ == TxState::SendingCf && now >= tx_next_cf_) {
    const std::size_t take = std::min<std::size_t>(7, tx_buf_.size() - tx_off_);
    emit(static_cast<std::uint8_t>((kCF << 4) | tx_next_seq_),
         std::span<const std::uint8_t>(tx_buf_).subspan(tx_off_, take), now);
    tx_off_ += take;
    tx_next_seq_ = (tx_next_seq_ + 1) & 0xF;  // 15 wraps to 0
    if (tx_off_ >= tx_buf_.size()) {
      abort_send();
      return;
    }
    if (tx_block_left_ > 0 && --tx_block_left_ == 0) {
      tx_state_ = TxState::WaitFc;
      tx_deadline_ = now + c_.n_bs;
      return;
    }
    tx_next_cf_ = now + tx_st_min_ns_;
  }
}

void IsoTpEndpoint::handle_fc(const CanFrame& f, Nanos now) {
  if (tx_state_ != TxState::WaitFc || f.dlc < 3) return;  // stray flow control
  switch (f.data[0] & 0xF) {
    case 0:  // clear to send
      tx_block_left_ = f.data[1];
      tx_st_min_ns_ = decode_st_min(f.data[2]);
      tx_state_ = TxState::SendingCf;
      tx_next_cf_ = now;
      pump(now);
      break;
    case 1:  // wait
      tx_deadline_ = now + c_.n_bs;
      break;
    case 2:  // overflow
      fail(IsoTpError::Overflow);
      abort_send();
      break;
    default:
      fail(IsoTpError::BadFrame);
      abort_send();
  }
}

void IsoTpEndpoint::abort_rx(IsoTpError e) {
  fail(e);
  rx_active_ = false;
  rx_buf_.clear();
}

void IsoTpEndpoint::tick(Nanos now) {
  if (rx_active_ && now - rx_last_ > c_.n_cr) abort_rx(IsoTpError::RxTimeout);
  if (tx_state_ == TxState::WaitFc && now > tx_deadline_) {
    fail(IsoTpError::TxTimeout);
    abort_send();
  } else if (tx_state_ == TxState::SendingCf) {
    pump(now);
  }
}

void IsoTpEndpoint::on_frame(const CanFrame& f, Nanos now) {
  if (f.id != c_.rx_id) return;
  if (rx_active_ && now - rx_last_ > c_.n_cr) abort_rx(IsoTpError::RxTimeout);  // then treat as idle
  if (f.dlc == 0) {
    fail(IsoTpError::BadFrame);
    return;
  }
  const std::uint8_t kind = f.data[0] >> 4;
  const std::uint8_t low = f.data[0] & 0xF;

  if (kind == kSF) {
    if (rx_active_) abort_rx(IsoTpError::Interrupted);
    if (low < 1 || low > 7 || f.dlc < 1 + low) {
      fail(IsoTpError::BadFrame);
      return;
    }
    on_message_(std::span<const std::uint8_t>(f.data.data() + 1, low), now);
  } else if (kind == kFF) {
    if (rx_active_) abort_rx(IsoTpError::Interrupted);
    const std::size_t total = (static_cast<std::size_t>(low) << 8) | f.data[1];
    if (f.dlc < 8 || total < 8) {  // also rejects the FD escape (length 0)
      fail(IsoTpError::BadFrame);
      return;
    }
    rx_buf_.assign(f.data.begin() + 2, f.data.begin() + 8);
    rx_total_ = total;
    rx_next_seq_ = 1;
    rx_last_ = now;
    rx_active_ = true;
    rx_block_count_ = 0;
    send_fc(0, now);
  } else if (kind == kCF) {
    if (!rx_active_) {
      fail(IsoTpError::UnexpectedCf);
      return;
    }
    if (low != rx_next_seq_) {
      abort_rx(IsoTpError::WrongSequence);
      return;
    }
    const std::size_t take = std::min<std::size_t>(7, rx_total_ - rx_buf_.size());  // last frame is padded
    rx_buf_.insert(rx_buf_.end(), f.data.begin() + 1, f.data.begin() + 1 + take);
    rx_last_ = now;
    if (rx_buf_.size() >= rx_total_) {
      rx_active_ = false;
      std::vector<std::uint8_t> done;
      done.swap(rx_buf_);
      on_message_(done, now);
      return;
    }
    rx_next_seq_ = (rx_next_seq_ + 1) & 0xF;
    if (c_.block_size > 0 && ++rx_block_count_ >= c_.block_size) {
      rx_block_count_ = 0;
      send_fc(0, now);
    }
  } else if (kind == kFC) {
    handle_fc(f, now);
  } else {
    fail(IsoTpError::BadFrame);
  }
}

}  // namespace sil
