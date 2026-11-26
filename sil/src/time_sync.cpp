#include "sil/time_sync.hpp"

#include "sil/generated/messages.hpp"

namespace sil {

void PtpMaster::send_sync(Nanos now) {
  dbc::PtpSync m;
  m.sync_t1_ns = now;
  m.sync_seq = seq_++;
  if (bus_.transmit(node_, make_frame(dbc::PtpSync::kId, m.pack()), now)) ++c_.syncs_sent;
}

void PtpMaster::on_frame(const CanFrame& f, Nanos when) {
  if (f.id != dbc::PtpDelayReq::kId) return;
  const auto req = dbc::PtpDelayReq::unpack(f.payload());
  if (!req) return;
  dbc::PtpDelayResp r;
  r.resp_t4_ns = when;  // t4: delivery time of the request
  r.resp_seq = req->req_seq;
  if (bus_.transmit(node_, make_frame(dbc::PtpDelayResp::kId, r.pack()), when)) ++c_.delay_resps_sent;
}

void PtpSlave::on_frame(const CanFrame& f, Nanos when) {
  if (f.id == dbc::PtpSync::kId) {
    const auto s = dbc::PtpSync::unpack(f.payload());
    if (!s) return;
    if (pending_) ++c_.exchanges_abandoned;
    pending_ = true;
    seq_ = static_cast<std::uint8_t>(s->sync_seq);
    t1_ = s->sync_t1_ns;
    t2_ = clock_.now(when);
    t3_ = t2_;  // the request is queued in the same instant, no processing delay modeled
    dbc::PtpDelayReq r;
    r.req_t3_ns = t3_;
    r.req_seq = seq_;
    if (bus_.transmit(node_, make_frame(dbc::PtpDelayReq::kId, r.pack()), when)) ++c_.delay_reqs_sent;
  } else if (f.id == dbc::PtpDelayResp::kId) {
    const auto r = dbc::PtpDelayResp::unpack(f.payload());
    if (!r) return;
    if (!pending_ || r->resp_seq != seq_) {
      ++c_.stale_responses_ignored;
      return;
    }
    pending_ = false;
    const Nanos t4 = r->resp_t4_ns;
    const Nanos estimate = ((t2_ - t1_) - (t4 - t3_)) / 2;
    ++c_.estimates;
    if (on_estimate_) on_estimate_(when, estimate, clock_.true_offset(when));
    clock_.adjust(-(estimate * gain_permille_) / 1000);
  }
}

}  // namespace sil
