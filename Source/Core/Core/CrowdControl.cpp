// Copyright 2026 Dolphin Emulator Project / Warp World
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/CrowdControl.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>

#ifdef _WIN32
#include <WinSock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "Common/Logging/Log.h"
#include "Common/SocketContext.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/State.h"
#include "Core/System.h"

namespace CrowdControl
{
#ifdef _WIN32
using Socket = SOCKET;
static constexpr Socket INVALID_SOCK = INVALID_SOCKET;
static void CloseSocket(Socket s)
{
  closesocket(s);
}
#else
using Socket = int;
static constexpr Socket INVALID_SOCK = -1;
static void CloseSocket(Socket s)
{
  close(s);
}
#endif

// Request opcodes. Keep in sync with docs/CrowdControlTCP.md.
enum class Opcode : u8
{
  Ping = 0x00,
  ReadMemory = 0x01,
  WriteMemory = 0x02,
  FreezeMemory = 0x03,
  UnfreezeMemory = 0x04,
  UnfreezeAll = 0x05,
  InvalidateJitCache = 0x06,
  DisplayMessage = 0x07,
  GetGameInfo = 0x08,
  SaveStatePush = 0x09,
  LoadStatePop = 0x0A,
  SetInvertedControls = 0x0B,
  SetSwappedButtons = 0x0C,
  CompareSwap = 0x0D,
};

enum class Result : u8
{
  Ok = 0x00,
  InvalidAddress = 0x01,
  InvalidRequest = 0x02,
  EmulatorNotRunning = 0x03,
  UnknownOpcode = 0x04,
  OperationFailed = 0x05,
};

// A request/response frame is at least a u32 request id plus a u8 opcode/result.
constexpr u32 MIN_FRAME_SIZE = 5;
// Largest legal frame: a full MEM2 write plus header. Anything bigger is a protocol error.
constexpr u32 MAX_FRAME_SIZE = 0x0800'0000 + 64;

static std::thread s_server_thread;
static std::atomic<bool> s_running = false;
static std::atomic<ConnectionStatus> s_connection_status = ConnectionStatus::Inactive;
static Core::System* s_system = nullptr;

static std::mutex s_freeze_mutex;
static std::map<u32, std::vector<u8>> s_freezes;

static constexpr u8 MAX_CONTROLLER_INDEX = 4;
static constexpr size_t CONTROLLER_TYPE_COUNT = static_cast<size_t>(ControllerType::Count);
static std::array<std::array<std::atomic<u64>, MAX_CONTROLLER_INDEX>, CONTROLLER_TYPE_COUNT>
    s_controller_modifiers{};

static std::optional<size_t> GetControllerTypeIndex(ControllerType type)
{
  const size_t index = static_cast<size_t>(type);
  if (index >= CONTROLLER_TYPE_COUNT)
    return std::nullopt;
  return index;
}

static u32 GetAllowedInversions(ControllerType type)
{
  constexpr u32 dpad = static_cast<u32>(InversionFlags::DPadHorizontal) |
                       static_cast<u32>(InversionFlags::DPadVertical);
  switch (type)
  {
  case ControllerType::GameCube:
    return dpad | static_cast<u32>(InversionFlags::MainStickX) |
           static_cast<u32>(InversionFlags::MainStickY) |
           static_cast<u32>(InversionFlags::CStickX) |
           static_cast<u32>(InversionFlags::CStickY);
  case ControllerType::WiiRemote:
    return dpad;
  case ControllerType::Nunchuk:
    return static_cast<u32>(InversionFlags::NunchukStickX) |
           static_cast<u32>(InversionFlags::NunchukStickY);
  case ControllerType::Classic:
    return dpad | static_cast<u32>(InversionFlags::LeftStickX) |
           static_cast<u32>(InversionFlags::LeftStickY) |
           static_cast<u32>(InversionFlags::RightStickX) |
           static_cast<u32>(InversionFlags::RightStickY);
  case ControllerType::Count:
    return 0;
  }
  return 0;
}

static u32 GetAllowedSwaps(ControllerType type)
{
  constexpr u32 face_buttons =
      static_cast<u32>(SwapFlags::AB) | static_cast<u32>(SwapFlags::XY);
  switch (type)
  {
  case ControllerType::GameCube:
    return face_buttons | static_cast<u32>(SwapFlags::LR);
  case ControllerType::WiiRemote:
    return static_cast<u32>(SwapFlags::AB) | static_cast<u32>(SwapFlags::OneTwo) |
           static_cast<u32>(SwapFlags::PlusMinus);
  case ControllerType::Nunchuk:
    return static_cast<u32>(SwapFlags::CZ);
  case ControllerType::Classic:
    return face_buttons | static_cast<u32>(SwapFlags::LR) |
           static_cast<u32>(SwapFlags::PlusMinus) | static_cast<u32>(SwapFlags::ZLZR);
  case ControllerType::Count:
    return 0;
  }
  return 0;
}

bool SetControllerInversions(ControllerType type, u8 index, InversionFlags flags)
{
  const std::optional<size_t> type_index = GetControllerTypeIndex(type);
  const u32 value = static_cast<u32>(flags);
  if (!type_index || index >= MAX_CONTROLLER_INDEX || (value & ~GetAllowedInversions(type)) != 0)
    return false;

  auto& state = s_controller_modifiers[*type_index][index];
  constexpr u64 inversion_mask = 0xFFFF'FFFF;
  u64 current = state.load(std::memory_order_relaxed);
  while (!state.compare_exchange_weak(current, (current & ~inversion_mask) | value,
                                      std::memory_order_relaxed))
  {
  }
  return true;
}

bool SetControllerSwaps(ControllerType type, u8 index, SwapFlags flags)
{
  const std::optional<size_t> type_index = GetControllerTypeIndex(type);
  const u32 value = static_cast<u32>(flags);
  if (!type_index || index >= MAX_CONTROLLER_INDEX || (value & ~GetAllowedSwaps(type)) != 0)
    return false;

  auto& state = s_controller_modifiers[*type_index][index];
  constexpr u64 swap_mask = 0xFFFF'FFFF'0000'0000;
  u64 current = state.load(std::memory_order_relaxed);
  while (!state.compare_exchange_weak(current, (current & ~swap_mask) | (u64(value) << 32),
                                      std::memory_order_relaxed))
  {
  }
  return true;
}

std::optional<ControllerModifiers> GetControllerModifiers(ControllerType type, u8 index)
{
  const std::optional<size_t> type_index = GetControllerTypeIndex(type);
  if (!type_index || index >= MAX_CONTROLLER_INDEX)
    return std::nullopt;

  const u64 packed = s_controller_modifiers[*type_index][index].load(std::memory_order_relaxed);
  return ControllerModifiers{static_cast<InversionFlags>(static_cast<u32>(packed)),
                             static_cast<SwapFlags>(static_cast<u32>(packed >> 32))};
}

// Save-state stack counter ("CCAuto{N}.sav"), kept compatible with the old
// SaveCCState/LoadCCState exports from dolphin-crowdcontrol.
static int s_state_stack_depth = 0;

static void SetConnectionStatus(ConnectionStatus status)
{
  const ConnectionStatus previous =
      s_connection_status.exchange(status, std::memory_order_relaxed);
  if (previous == status || !s_system)
    return;

  Core::QueueHostJob([](Core::System& system) { Core::UpdateTitle(system); });
}

static void ResetEffectState()
{
  {
    std::lock_guard lock(s_freeze_mutex);
    s_freezes.clear();
  }
  for (auto& controllers : s_controller_modifiers)
  {
    for (auto& modifiers : controllers)
      modifiers.store(0, std::memory_order_relaxed);
  }
}

void ApplyFreezes(const Core::CPUThreadGuard& guard)
{
  std::lock_guard lock(s_freeze_mutex);
  for (const auto& [address, bytes] : s_freezes)
  {
    if (!PowerPC::MMU::HostIsRAMAddress(guard, address))
      continue;

    for (u32 offset = 0; offset < bytes.size(); ++offset)
      PowerPC::MMU::HostWrite<u8>(guard, bytes[offset], address + offset);
  }
}

// Resolves a guest address range to host memory, mirroring how external tools used to
// locate MEM1/MEM2 with ReadProcessMemory/WriteProcessMemory. Accesses are intentionally
// unsynchronized with the CPU thread; this matches the semantics packs were built against.
static std::span<u8> ResolveEmulatedRange(u32 address, u32 size)
{
  auto& memory = s_system->GetMemory();
  if (!memory.IsInitialized() || size == 0)
    return {};

  const u32 masked = address & 0x3FFFFFFF;

  // MEM1 (0x80000000 / 0xC0000000 mirrors)
  if (masked < memory.GetRamSizeReal() && size <= memory.GetRamSizeReal() - masked)
    return {memory.GetRAM() + masked, size};

  // MEM2 (Wii only, 0x90000000 / 0xD0000000 mirrors)
  if (memory.GetEXRAM() != nullptr && (masked >> 28) == 0x1)
  {
    const u32 offset = masked & 0x0FFFFFFF;
    if (offset < memory.GetExRamSizeReal() && size <= memory.GetExRamSizeReal() - offset)
      return {memory.GetEXRAM() + offset, size};
  }

  return {};
}

template <typename T>
static T ReadLE(const u8* data)
{
  T value;
  std::memcpy(&value, data, sizeof(T));
  return value;  // All supported hosts are little-endian.
}

template <typename T>
static void AppendLE(std::vector<u8>& buffer, T value)
{
  const auto* bytes = reinterpret_cast<const u8*>(&value);
  buffer.insert(buffer.end(), bytes, bytes + sizeof(T));
}

struct Response
{
  Result result = Result::Ok;
  std::vector<u8> body;
};

static Response HandleRequest(Opcode opcode, std::span<const u8> body)
{
  Response response;
  auto& system = *s_system;

  switch (opcode)
  {
  case Opcode::Ping:
  {
    AppendLE<u32>(response.body, PROTOCOL_VERSION);
    break;
  }

  case Opcode::ReadMemory:
  {
    if (body.size() != 8)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 address = ReadLE<u32>(body.data());
    const u32 size = ReadLE<u32>(body.data() + 4);
    const std::span<u8> range = ResolveEmulatedRange(address, size);
    if (range.empty())
    {
      response.result = Result::InvalidAddress;
      break;
    }
    response.body.assign(range.begin(), range.end());
    break;
  }

  case Opcode::WriteMemory:
  {
    if (body.size() < 5)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 address = ReadLE<u32>(body.data());
    const u32 size = static_cast<u32>(body.size() - 4);
    const std::span<u8> range = ResolveEmulatedRange(address, size);
    if (range.empty())
    {
      response.result = Result::InvalidAddress;
      break;
    }
    std::memcpy(range.data(), body.data() + 4, size);
    break;
  }

  case Opcode::FreezeMemory:
  {
    if (body.size() < 5 || body.size() > 12)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 address = ReadLE<u32>(body.data());
    std::lock_guard lock(s_freeze_mutex);
    s_freezes[address] = std::vector<u8>(body.begin() + 4, body.end());
    break;
  }

  case Opcode::UnfreezeMemory:
  {
    if (body.size() != 4)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 address = ReadLE<u32>(body.data());
    std::lock_guard lock(s_freeze_mutex);
    s_freezes.erase(address);
    break;
  }

  case Opcode::UnfreezeAll:
  {
    std::lock_guard lock(s_freeze_mutex);
    s_freezes.clear();
    break;
  }

  case Opcode::InvalidateJitCache:
  {
    if (!body.empty() && body.size() != 8)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    if (!Core::IsRunning(system))
    {
      response.result = Result::EmulatorNotRunning;
      break;
    }
    const Core::CPUThreadGuard guard(system);
    if (body.empty())
    {
      system.GetJitInterface().ClearCache(guard);
    }
    else
    {
      const u32 address = ReadLE<u32>(body.data());
      const u32 size = ReadLE<u32>(body.data() + 4);
      system.GetJitInterface().InvalidateICache(address, size, false);
    }
    break;
  }

  case Opcode::DisplayMessage:
  {
    if (body.size() < 4)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 time_in_ms = ReadLE<u32>(body.data());
    std::string message(reinterpret_cast<const char*>(body.data()) + 4, body.size() - 4);
    Core::DisplayMessage(std::move(message), static_cast<int>(time_in_ms));
    break;
  }

  case Opcode::GetGameInfo:
  {
    auto& memory = system.GetMemory();
    AppendLE<u8>(response.body, static_cast<u8>(Core::GetState(system)));
    AppendLE<u32>(response.body, memory.IsInitialized() ? memory.GetRamSizeReal() : 0);
    AppendLE<u32>(response.body,
                  memory.IsInitialized() && memory.GetEXRAM() ? memory.GetExRamSizeReal() : 0);
    const std::string game_id = SConfig::GetInstance().GetGameID();
    response.body.insert(response.body.end(), game_id.begin(), game_id.end());
    break;
  }

  case Opcode::SaveStatePush:
  {
    if (!Core::IsRunning(system))
    {
      response.result = Result::EmulatorNotRunning;
      break;
    }
    ++s_state_stack_depth;
    State::SaveAs(system, fmt::format("CCAuto{}.sav", s_state_stack_depth));
    break;
  }

  case Opcode::LoadStatePop:
  {
    if (!Core::IsRunning(system))
    {
      response.result = Result::EmulatorNotRunning;
      break;
    }
    if (s_state_stack_depth <= 0)
    {
      response.result = Result::OperationFailed;
      break;
    }
    State::LoadAs(system, fmt::format("CCAuto{}.sav", s_state_stack_depth));
    --s_state_stack_depth;
    break;
  }

  case Opcode::SetInvertedControls:
  {
    if (body.size() != 6)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const auto type = static_cast<ControllerType>(body[0]);
    const u8 index = body[1];
    const auto flags = static_cast<InversionFlags>(ReadLE<u32>(body.data() + 2));
    if (!SetControllerInversions(type, index, flags))
      response.result = Result::InvalidRequest;
    break;
  }

  case Opcode::SetSwappedButtons:
  {
    if (body.size() != 6)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const auto type = static_cast<ControllerType>(body[0]);
    const u8 index = body[1];
    const auto flags = static_cast<SwapFlags>(ReadLE<u32>(body.data() + 2));
    if (!SetControllerSwaps(type, index, flags))
      response.result = Result::InvalidRequest;
    break;
  }

  case Opcode::CompareSwap:
  {
    if (body.size() != 6)
    {
      response.result = Result::InvalidRequest;
      break;
    }
    const u32 address = ReadLE<u32>(body.data());
    const u8 test = body[4];
    const u8 new_val = body[5];
    const std::span<u8> range = ResolveEmulatedRange(address, 1);
    if (range.empty())
    {
      response.result = Result::InvalidAddress;
      break;
    }
    const u8 orig = range[0];
    response.body.push_back(orig);
    if (orig == test)
      range[0] = new_val;
    break;
  }

  default:
    response.result = Result::UnknownOpcode;
    break;
  }

  return response;
}

static bool SendAll(Socket sock, const u8* data, size_t size)
{
  size_t sent = 0;
  while (sent < size)
  {
    const auto result =
        send(sock, reinterpret_cast<const char*>(data) + sent, static_cast<int>(size - sent), 0);
    if (result <= 0)
      return false;
    sent += static_cast<size_t>(result);
  }
  return true;
}

// Consumes complete frames from rx_buffer, dispatching each request and sending its
// response. Returns false on a protocol violation (caller should drop the connection).
static bool ProcessReceiveBuffer(Socket client, std::vector<u8>& rx_buffer)
{
  while (rx_buffer.size() >= sizeof(u32))
  {
    const u32 frame_size = ReadLE<u32>(rx_buffer.data());
    if (frame_size < MIN_FRAME_SIZE || frame_size > MAX_FRAME_SIZE)
    {
      ERROR_LOG_FMT(CORE, "Crowd Control: bad frame size {:#x}, dropping client", frame_size);
      return false;
    }
    if (rx_buffer.size() < sizeof(u32) + frame_size)
      return true;  // Incomplete frame; wait for more data.

    const u8* frame = rx_buffer.data() + sizeof(u32);
    const u32 request_id = ReadLE<u32>(frame);
    const Opcode opcode = static_cast<Opcode>(frame[4]);
    const std::span<const u8> body(frame + MIN_FRAME_SIZE, frame_size - MIN_FRAME_SIZE);

    const Response response = HandleRequest(opcode, body);

    std::vector<u8> out;
    out.reserve(sizeof(u32) + MIN_FRAME_SIZE + response.body.size());
    AppendLE<u32>(out, MIN_FRAME_SIZE + static_cast<u32>(response.body.size()));
    AppendLE<u32>(out, request_id);
    AppendLE<u8>(out, static_cast<u8>(response.result));
    out.insert(out.end(), response.body.begin(), response.body.end());

    if (!SendAll(client, out.data(), out.size()))
      return false;

    rx_buffer.erase(rx_buffer.begin(), rx_buffer.begin() + sizeof(u32) + frame_size);
  }
  return true;
}

static void ServerThread(u16 port)
{
  Common::SocketContext socket_context;

  const Socket listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener == INVALID_SOCK)
  {
    ERROR_LOG_FMT(CORE, "Crowd Control: failed to create server socket");
    return;
  }

  const int on = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(listener, 1) != 0)
  {
    ERROR_LOG_FMT(CORE, "Crowd Control: failed to bind/listen on 127.0.0.1:{}", port);
    CloseSocket(listener);
    return;
  }

  NOTICE_LOG_FMT(CORE, "Crowd Control: listening on 127.0.0.1:{}", port);
  SetConnectionStatus(ConnectionStatus::Disconnected);

  Socket client = INVALID_SOCK;
  std::vector<u8> rx_buffer;
  bool client_has_received_data = false;

  const auto drop_client = [&] {
    if (client != INVALID_SOCK)
    {
      CloseSocket(client);
      client = INVALID_SOCK;
    }
    rx_buffer.clear();
    client_has_received_data = false;
    // Don't leave stale effects running if the Crowd Control app goes away.
    ResetEffectState();
    if (s_running.load(std::memory_order_relaxed))
      SetConnectionStatus(ConnectionStatus::Disconnected);
  };

  while (s_running.load(std::memory_order_relaxed))
  {
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(listener, &read_fds);
    if (client != INVALID_SOCK)
      FD_SET(client, &read_fds);

#ifdef _WIN32
    const int nfds = 0;  // Ignored by Winsock.
#else
    const int nfds = static_cast<int>(std::max(listener, client)) + 1;
#endif
    timeval timeout{};
    timeout.tv_usec = 50000;
    const int ready = select(nfds, &read_fds, nullptr, nullptr, &timeout);
    if (ready <= 0)
      continue;

    if (FD_ISSET(listener, &read_fds))
    {
      const Socket new_client = accept(listener, nullptr, nullptr);
      if (new_client != INVALID_SOCK)
      {
        // Only one client is served at a time; a new connection replaces the old one
        // so the Crowd Control app can always recover by reconnecting.
        drop_client();
        client = new_client;
        client_has_received_data = false;
        SetConnectionStatus(ConnectionStatus::Connecting);
        INFO_LOG_FMT(CORE, "Crowd Control: client connected");
      }
    }

    if (client != INVALID_SOCK && FD_ISSET(client, &read_fds))
    {
      char buffer[8192];
      const auto received = recv(client, buffer, sizeof(buffer), 0);
      if (received <= 0)
      {
        INFO_LOG_FMT(CORE, "Crowd Control: client disconnected");
        drop_client();
        continue;
      }
      if (!client_has_received_data)
      {
        client_has_received_data = true;
        SetConnectionStatus(ConnectionStatus::Connected);
      }
      rx_buffer.insert(rx_buffer.end(), buffer, buffer + received);
      if (!ProcessReceiveBuffer(client, rx_buffer))
        drop_client();
    }
  }

  drop_client();
  CloseSocket(listener);
  SetConnectionStatus(ConnectionStatus::Inactive);
}

void Init(Core::System& system, u16 port)
{
  if (s_running)
    return;

  s_system = &system;
  s_state_stack_depth = 0;
  ResetEffectState();
  s_connection_status.store(ConnectionStatus::Inactive, std::memory_order_relaxed);
  s_running = true;
  s_server_thread = std::thread(ServerThread, port);
}

void Shutdown()
{
  if (!s_running)
    return;

  s_running = false;
  if (s_server_thread.joinable())
    s_server_thread.join();
  ResetEffectState();
  s_connection_status.store(ConnectionStatus::Inactive, std::memory_order_relaxed);
  s_system = nullptr;
}

bool IsActive()
{
  return s_running;
}

ConnectionStatus GetConnectionStatus()
{
  return s_connection_status.load(std::memory_order_relaxed);
}

std::string GetTitleSuffix()
{
  // Status is shown via the colored badge on the render window icon only.
  return {};
}
}  // namespace CrowdControl
