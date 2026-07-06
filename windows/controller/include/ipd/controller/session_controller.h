// Session orchestration.
//
// Owns the listener, the handshake, the virtual display lifecycle and the
// streaming pipeline, and holds them in the order the requirements specify:
//
//   client connects
//   handshake and version check
//   pairing or authentication
//   display configuration negotiated
//   virtual display created
//   pipeline started
//   ...
//   client disconnects
//   pipeline stopped
//   virtual display removed
//
// The last two steps are the ones that matter most for correctness. The display
// must go away when the client does, on every exit path including a crash of
// the client, a Wi-Fi drop, and a forced shutdown of this process.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "ipd/common/config.h"
#include "ipd/common/paired_devices.h"
#include "ipd/controller/adaptive_quality.h"
#include "ipd/controller/diagnostics.h"
#include "ipd/controller/session_state.h"
#include "ipd/controller/stream_pipeline.h"
#include "ipd/controller/virtual_display.h"
#include "ipd/transport/control_channel.h"
#include "ipd/transport/mdns_responder.h"
#include "ipd/transport/media_sender.h"
#include "ipd/transport/socket.h"

namespace ipd::controller {

// How the user is asked to approve a new device. The console build prints the
// code and waits; a graphical build would show a dialog. Returning false
// rejects the pairing.
using PairingPrompt =
    std::function<bool(const std::string& device_name, const std::string& pairing_code)>;

class SessionController {
 public:
  SessionController();
  ~SessionController();

  SessionController(const SessionController&) = delete;
  SessionController& operator=(const SessionController&) = delete;

  bool Start(const ipd::common::AppSettings& settings);
  void Stop();

  bool running() const { return running_.load(); }
  SessionState state() const { return session_.state(); }

  const Diagnostics& diagnostics() const { return diagnostics_; }
  Diagnostics& diagnostics() { return diagnostics_; }

  void SetPairingPrompt(PairingPrompt prompt);

  // Ends the current session without stopping the listener, so a new client can
  // connect straight afterwards.
  void DisconnectCurrentSession(protocol::DisconnectReason reason, const std::string& detail);

  // Forgets a paired device, so it must be approved again next time.
  bool ForgetDevice(const std::string& device_id);
  std::vector<ipd::common::PairedDevice> PairedDevices() const;

  std::string listen_address() const;
  std::uint16_t control_port() const;

 private:
  void AcceptLoop();
  void RunSession(transport::TcpSocket socket);
  void TeardownSession();

  // Handshake steps. Each returns false to end the session, having already set
  // the disconnect reason.
  bool DoHello(transport::ControlChannel& channel, protocol::HelloMessage& hello);
  bool DoAuthenticate(transport::ControlChannel& channel, const protocol::HelloMessage& hello);
  bool DoPair(transport::ControlChannel& channel, const protocol::HelloMessage& hello);
  bool DoCapabilities(transport::ControlChannel& channel);
  bool DoDisplayConfig(transport::ControlChannel& channel);
  bool StartStreaming(transport::ControlChannel& channel);

  // Chooses the mode to grant. Never simply echoes what the client asked for:
  // the request is intersected with what the host supports and clamped.
  protocol::DisplayMode NegotiateMode(const protocol::DisplayConfigMessage& request) const;

  void HandleControlMessage(transport::ControlChannel& channel,
                            const transport::ControlMessage& message);
  void SendPing(transport::ControlChannel& channel);
  void TelemetryTick(transport::ControlChannel& channel);

  bool StartAdvertising();
  void StopAdvertising();
  void UpdateAdvertisedAvailability(bool busy);

  ipd::common::AppSettings settings_;
  ipd::common::PairedDeviceStore paired_devices_;
  std::string paired_devices_path_;

  transport::TcpListener listener_;
  transport::MediaSender media_sender_;
  transport::MdnsResponder mdns_;

  SessionStateMachine session_;
  VirtualDisplayManager display_;
  StreamPipeline pipeline_;
  AdaptiveQualityController quality_;
  Diagnostics diagnostics_;

  std::thread accept_thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> session_should_end_{false};

  // Set while a session is live so a second client is refused rather than
  // silently replacing the first. Version one supports a single iPad.
  std::atomic<bool> session_active_{false};

  PairingPrompt pairing_prompt_;
  mutable std::mutex prompt_mutex_;

  // Per session state, valid only while a session is running.
  protocol::CapabilitiesMessage client_capabilities_;
  protocol::DisplayMode granted_mode_;
  std::string session_id_;
  std::string device_id_;
  std::string device_name_;
  std::uint32_t media_token_ = 0;
  std::uint32_t ping_sequence_ = 0;
  std::uint64_t last_pong_us_ = 0;
  ClientTelemetry previous_telemetry_;

  std::string local_address_;
};

}  // namespace ipd::controller
