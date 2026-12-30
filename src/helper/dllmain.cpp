// wecom-reception-helper.dll
// 注入到企业微信进程内：连接 collector 的命名管道，上行推送事件，
// 下行接收发送指令。Hook 点按版本档案启用，未知版本拒绝、明确报错。

#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/protocol.h"
#include "helper/profiles.h"

using json = nlohmann::json;

namespace {

std::atomic<bool> g_running{false};
HANDLE g_pipe = INVALID_HANDLE_VALUE;
std::mutex g_write_mutex;
std::string g_token;
std::string g_host_version;
const wecom::Profile* g_profile = nullptr;

std::string ModuleDir(HMODULE module) {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(module, path, MAX_PATH);
  std::string p(path);
  auto pos = p.find_last_of("\\/");
  return pos == std::string::npos ? std::string() : p.substr(0, pos);
}

std::string ReadFileTrim(const std::string& path) {
  HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  char buf[256] = {};
  DWORD read = 0;
  ReadFile(f, buf, sizeof(buf) - 1, &read, nullptr);
  CloseHandle(f);
  std::string s(buf, read);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
    s.pop_back();
  return s;
}

std::string HostExeVersion() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  DWORD handle = 0;
  DWORD size = GetFileVersionInfoSizeA(path, &handle);
  if (!size) return {};
  std::vector<char> data(size);
  if (!GetFileVersionInfoA(path, 0, size, data.data())) return {};
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!VerQueryValueA(data.data(), "\\", reinterpret_cast<void**>(&info), &len))
    return {};
  char buf[64] = {};
  snprintf(buf, sizeof(buf), "%lu.%lu.%lu.%lu",
           HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
           HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
  return buf;
}

bool SendJson(const json& j) {
  std::string line = j.dump();
  line.push_back('\n');
  std::lock_guard<std::mutex> lock(g_write_mutex);
  if (g_pipe == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  return WriteFile(g_pipe, line.data(), static_cast<DWORD>(line.size()),
                   &written, nullptr) != FALSE;
}

json ModuleListJson() {
  json modules = json::array();
  HMODULE mods[1024];
  DWORD needed = 0;
  if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
    DWORD count = needed / sizeof(HMODULE);
    for (DWORD i = 0; i < count; ++i) {
      char name[MAX_PATH] = {};
      char path[MAX_PATH] = {};
      GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, MAX_PATH);
      GetModuleFileNameExA(GetCurrentProcess(), mods[i], path, MAX_PATH);
      MODULEINFO mi = {};
      GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi));
      modules.push_back({{"name", name},
                         {"path", path},
                         {"base", reinterpret_cast<uintptr_t>(mi.lpBaseOfDll)},
                         {"size", mi.SizeOfImage}});
    }
  }
  return modules;
}

void HandleCommand(const json& cmd) {
  std::string type = cmd.value("type", "");
  std::string request_id = cmd.value("request_id", "");

  json ack = {{"event", "command.ack"},
              {"request_id", request_id},
              {"command", type}};

  if (!g_profile) {
    ack["status"] = "failed";
    ack["error_code"] = wecom::kErrVersionUnsupported;
    ack["error_message"] = "no profile for WeCom " + g_host_version;
  } else if (!g_profile->hooks_ready) {
    // 档案存在但 Hook 点尚未定位/未过回归：明确失败，绝不假装已发送。
    ack["status"] = "failed";
    ack["error_code"] = wecom::kErrProfileNotReady;
    ack["error_message"] =
        "profile " + g_host_version + " is diagnostic only";
  } else {
    // TODO(阶段1): 按档案调用企微内部发送函数，并以真实回执回 ack。
    ack["status"] = "failed";
    ack["error_code"] = wecom::kErrProfileNotReady;
    ack["error_message"] = "send hook not implemented";
  }
  SendJson(ack);
}

void PipeLoop() {
  // 连接 collector（注入前 collector 已建好管道并写入令牌文件）
  for (int i = 0; i < 50 && g_running; ++i) {
    g_pipe = CreateFileA(wecom::kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                         nullptr, OPEN_EXISTING, 0, nullptr);
    if (g_pipe != INVALID_HANDLE_VALUE) break;
    Sleep(200);
  }
  if (g_pipe == INVALID_HANDLE_VALUE) return;

  g_host_version = HostExeVersion();
  g_profile = wecom::FindProfile(g_host_version);

  SendJson({{"event", wecom::kEventHelperHello},
            {"token", g_token},
            {"pid", GetCurrentProcessId()},
            {"wecom_version", g_host_version},
            {"profile_found", g_profile != nullptr},
            {"hooks_ready", g_profile && g_profile->hooks_ready},
            {"modules", ModuleListJson()}});

  std::string buffer;
  char chunk[4096];
  while (g_running) {
    DWORD read = 0;
    if (!ReadFile(g_pipe, chunk, sizeof(chunk), &read, nullptr) || read == 0)
      break;
    buffer.append(chunk, read);
    size_t pos;
    while ((pos = buffer.find('\n')) != std::string::npos) {
      std::string line = buffer.substr(0, pos);
      buffer.erase(0, pos + 1);
      if (line.empty()) continue;
      try {
        HandleCommand(json::parse(line));
      } catch (...) {
        // 坏指令忽略并继续，不让企微进程因解析异常受影响
      }
    }
  }
  CloseHandle(g_pipe);
  g_pipe = INVALID_HANDLE_VALUE;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(module);
    g_token = ReadFileTrim(ModuleDir(module) + "\\" + wecom::kTokenFileName);
    g_running = true;
    std::thread(PipeLoop).detach();
  } else if (reason == DLL_PROCESS_DETACH) {
    g_running = false;
  }
  return TRUE;
}
