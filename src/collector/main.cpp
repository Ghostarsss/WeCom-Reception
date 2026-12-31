// wecom-reception-collector.exe
// 采集端：检测并注入企业微信、管理 helper 的 IPC 管道、
// 对 Java 后台提供 HTTP 接口（状态查询 / 发送消息），事件回调推送后台。

#define NOMINMAX
#include <winsock2.h>
#include <bcrypt.h>
#include <gdiplus.h>
#include <algorithm>
#include <deque>
#include <charconv>
#include <windows.h>
#include <tlhelp32.h>
#include <iphlpapi.h>
#pragma comment(lib,"iphlpapi.lib")
#include <winhttp.h>
#include <wincred.h>
#include <set>
#include <ctime>
#include <memory>
#include <filesystem>
#include <future>
#include <shlobj.h>
#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/protocol.h"
#include "helper_embedded.h"

using json = nlohmann::json;

namespace {

struct Config {
  int http_port = 18080;
  std::string token;          // HTTP 与 IPC 共用令牌，未指定则随机生成
  std::string callback_url;   // 后台事件回调地址，可空
  std::string helper_path;    // helper.dll 路径，默认与 exe 同目录
  bool inject = true;
};

Config g_cfg;
std::atomic<bool> g_running{true};

std::mutex g_state_mutex;
json g_helper_state = {{"connected", false}};
HANDLE g_pipe = INVALID_HANDLE_VALUE;
std::mutex g_pipe_write_mutex;

std::mutex g_ack_mutex;
std::condition_variable g_ack_cv;
std::map<std::string, json> g_acks;

#include "runtime.inc"
#include "inbox.inc"
#include "bjx_callback.inc"
#include "platform.inc"
#include "bjx_actions.inc"
std::string ExeDir() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  std::string p(path);
  auto pos = p.find_last_of("\\/");
  return pos == std::string::npos ? std::string(".") : p.substr(0, pos);
}

std::string FileVersion(const std::string& path) {
  DWORD handle = 0;
  DWORD size = GetFileVersionInfoSizeA(path.c_str(), &handle);
  if (!size) return {};
  std::vector<char> data(size);
  if (!GetFileVersionInfoA(path.c_str(), 0, size, data.data())) return {};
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

struct WeComProcess {
  DWORD pid;
  std::string exe_path;
  std::string version;
};

std::vector<WeComProcess> FindWeComProcesses() {
  std::vector<WeComProcess> result;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return result;
  PROCESSENTRY32 entry = {sizeof(entry)};
  if (Process32First(snap, &entry)) {
    do {
      if (_stricmp(entry.szExeFile, "WXWork.exe") != 0) continue;
      WeComProcess proc{entry.th32ProcessID, "", ""};
      HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                             entry.th32ProcessID);
      if (h) {
        char path[MAX_PATH] = {};
        DWORD len = MAX_PATH;
        if (QueryFullProcessImageNameA(h, 0, path, &len)) {
          proc.exe_path = path;
          proc.version = FileVersion(path);
        }
        CloseHandle(h);
      }
      result.push_back(proc);
    } while (Process32Next(snap, &entry));
  }
  CloseHandle(snap);
  return result;
}

bool InjectHelper(DWORD pid, const std::string& dll_path) {
  HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                PROCESS_VM_READ,
                            FALSE, pid);
  if (!proc) {
    Log("inject: OpenProcess failed, err=" + std::to_string(GetLastError()));
    return false;
  }
  size_t bytes = (dll_path.size() + 1) * sizeof(wchar_t);
  std::wstring wide(dll_path.begin(), dll_path.end());
  void* remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
                                PAGE_READWRITE);
  bool ok = false;
  if (remote &&
      WriteProcessMemory(proc, remote, wide.c_str(), bytes, nullptr)) {
    auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        GetProcAddress(GetModuleHandleA("kernel32.dll"), "LoadLibraryW"));
    HANDLE thread =
        CreateRemoteThread(proc, nullptr, 0, load_library, remote, 0, nullptr);
    if (thread) {
      WaitForSingleObject(thread, 10000);
      DWORD exit_code = 0;
      GetExitCodeThread(thread, &exit_code);
      ok = exit_code != 0;
      CloseHandle(thread);
    }
  }
  if (remote) VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
  CloseHandle(proc);
  Log(std::string("inject pid=") + std::to_string(pid) +
      (ok ? " ok" : " FAILED"));
  return ok;
}

bool PipeSend(const json& j) {
  std::string line = j.dump();
  line.push_back('\n');
  std::lock_guard<std::mutex> lock(g_pipe_write_mutex);
  if (g_pipe == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  return WriteFile(g_pipe, line.data(), static_cast<DWORD>(line.size()),
                   &written, nullptr) != FALSE;
}

// 把事件 POST 给后台（仅 http，内网部署足够；需要 https 时在后台侧加反代）
bool PostCallback(const json& event) {
  bool delivered=false;
  // 解析 http://host:port/path
  std::string url = g_cfg.callback_url;
  const std::string prefix = "http://";
  if (url.rfind(prefix, 0) != 0) {
    return false;
  }
  std::string rest = url.substr(prefix.size());
  auto slash = rest.find('/');
  std::string hostport = rest.substr(0, slash);
  std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
  std::string host = hostport;
  int port = 80;
  auto colon = hostport.find(':');
  if (colon != std::string::npos) {
    host = hostport.substr(0, colon);
    port = atoi(hostport.substr(colon + 1).c_str());
  }

  std::wstring whost(host.begin(), host.end());
  std::wstring wpath(path.begin(), path.end());
  HINTERNET session = WinHttpOpen(L"WeComReception/0.1",
                                  WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr,
                                  nullptr, 0);
  if (!session) return false;
  WinHttpSetTimeouts(session,2000,2000,3000,3000);
  HINTERNET conn = WinHttpConnect(session, whost.c_str(),
                                  static_cast<INTERNET_PORT>(port), 0);
  if (conn) {
    HINTERNET req = WinHttpOpenRequest(conn, L"POST", wpath.c_str(), nullptr,
                                       nullptr, nullptr, 0);
    if (req) {
      std::string headers = "Content-Type: application/json\r\nX-WeCom-Token: " +
                            g_cfg.token + "\r\n";
      std::wstring wheaders(headers.begin(), headers.end());
      std::string body = event.dump();
      DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER, status=0, size=sizeof(status);
      delivered=WinHttpSetOption(req,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) &&
          WinHttpSendRequest(req, wheaders.c_str(),
                         static_cast<DWORD>(wheaders.size()),
                         const_cast<char*>(body.data()),
                         static_cast<DWORD>(body.size()),
                          static_cast<DWORD>(body.size()), 0) &&
          WinHttpReceiveResponse(req, nullptr) &&
          WinHttpQueryHeaders(req,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                              nullptr,&status,&size,nullptr) && status>=200 && status<300;
      WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(conn);
  }
  WinHttpCloseHandle(session);
  return delivered;
}

#include "callbacks.inc"
void OnHelperEvent(const json& event) {
  std::string name = event.value("event", "");
  if (name == wecom::kEventHelperHello) {
    if (event.value("token", "") != g_cfg.token) {
      Log("helper hello with bad token, ignored");
      return;
    }
    {
      std::lock_guard<std::mutex> lock(g_state_mutex);
      g_helper_state = event;
      g_helper_state["connected"] = true;
      g_helper_state.erase("token");
    }
    Log("helper connected: pid=" +
        std::to_string(event.value("pid", 0)) +
        " wecom=" + event.value("wecom_version", std::string("?")) +
        " profile_found=" +
        std::string(event.value("profile_found", false) ? "yes" : "no") +
        " hooks_ready=" +
        std::string(event.value("hooks_ready", false) ? "yes" : "no"));
  } else if (name == wecom::kEventMessageReceived) {
    json result;
    if(inbox::add(event,"component",result)!=200) Log("消息格式不完整，未加入收件箱");
  } else if (name == "command.ack") {
    {
      std::lock_guard<std::mutex> lock(g_ack_mutex);
      g_acks[event.value("request_id", "")] = event;
    }
    g_ack_cv.notify_all();
  }
  json safe=event;
  safe.erase("token");
  if (name==wecom::kEventHelperHello) safe.erase("modules");
  if (name=="command.ack") Log("收到指令回执");
  EnqueueCallback(std::move(safe));
}

HANDLE CreateCollectorPipe() {
  return CreateNamedPipeA(
        wecom::kPipeName, PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0,
        nullptr);
}

void PipeServerLoop(HANDLE pipe) {
  while (g_running) {
    if (pipe == INVALID_HANDLE_VALUE) pipe = CreateCollectorPipe();
    if (pipe == INVALID_HANDLE_VALUE) {
      DWORD error = GetLastError();
      if (error == ERROR_PIPE_BUSY) {
        Log("通信管道被占用，重建失败。请退出其他采集器后重启。");
        return;
      }
      Log("通信管道创建失败，错误码 " + std::to_string(error));
      Sleep(1000);
      continue;
    }
    Log("等待客户端组件连接");
    if (!ConnectNamedPipe(pipe, nullptr) &&
        GetLastError() != ERROR_PIPE_CONNECTED) {
      CloseHandle(pipe);
      pipe = INVALID_HANDLE_VALUE;
      continue;
    }
    bool verified=false;
    std::string buffer;
    char chunk[8192];
    bool rejected=false;
    while (g_running && !rejected) {
      DWORD read = 0;
      if (!ReadFile(pipe, chunk, sizeof(chunk), &read, nullptr) || read == 0)
        break;
      buffer.append(chunk, read);
      if(buffer.size()>2097152) break;
      size_t pos;
      while ((pos = buffer.find('\n')) != std::string::npos) {
        std::string line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);
        if (line.empty()) continue;
        try {
          auto event=json::parse(line);
          if(!verified) {
            if(event.value("event", "")!=wecom::kEventHelperHello ||
               event.value("token", "")!=g_cfg.token) { rejected=true; break; }
            std::lock_guard<std::mutex> lock(g_pipe_write_mutex);
            g_pipe=pipe;
            verified=true;
          }
          OnHelperEvent(event);
        } catch (...) {
          Log("bad json from helper ignored");
        }
      }
    }
    {
      std::lock_guard<std::mutex> lock(g_pipe_write_mutex);
      g_pipe = INVALID_HANDLE_VALUE;
    }
    {
      std::lock_guard<std::mutex> lock(g_state_mutex);
      g_helper_state = {{"connected", false}};
    }
    Log("客户端组件已断开");
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
  }
}

// ---------- 极简 HTTP 服务（仅 127.0.0.1） ----------

std::string HttpResponse(int code, const json& body) {
  std::string payload = body.dump(-1, ' ', false, json::error_handler_t::replace);
  return "HTTP/1.1 " + std::to_string(code) +
         " OK\r\nContent-Type: application/json\r\nContent-Length: " +
         std::to_string(payload.size()) +
         "\r\nConnection: close\r\n\r\n" + payload;
}

bool Authorized(const std::string& headers) {
  return (headers + "\r\n").find("\r\nAuthorization: Bearer " + g_cfg.token + "\r\n") != std::string::npos;
}

std::string HandleHttp(const std::string& request) {
  auto header_end = request.find("\r\n\r\n");
  std::string headers = request.substr(0, header_end);
  std::string body = header_end == std::string::npos
                         ? ""
                         : request.substr(header_end + 4);

  bool is_status = headers.rfind("GET /api/v1/status HTTP/", 0) == 0;
  bool is_send = headers.rfind("POST /api/v1/messages/send HTTP/", 0) == 0;
  bool is_platform = !platform::origin.empty() && headers.rfind("POST /api/v1/platform/messages HTTP/",0)==0;
  bool receive=headers.rfind("POST /api/v1/messages/receive HTTP/",0)==0;
  bool historyRequest=headers.rfind("GET /api/v1/messages/history HTTP/",0)==0;
  if(bjx::matches(headers)) {
    json result;
    std::string reason=body.empty()?"请求体为空，检查是否使用 Content-Length":"不是有效的 UTF-8 JSON";
    try {
      auto event=json::parse(body);
      if(bjx::acceptEvent(event,result,reason)==200) {
        result["success"]=true;
        return HttpResponse(200,result);
      }
    } catch(const json::exception&) {}
    ++bjx::rejected;
    // Diagnostic labels are constant strings, never include payload data or URLs.
    static std::mutex errorMutex;
    static std::set<std::string> reported;
    std::lock_guard<std::mutex> lock(errorMutex);
    if(reported.insert(reason).second) Log("北极熊回调失败："+reason);
    return HttpResponse(400,{{"error","INVALID_BJX_EVENT"}});
  }
  if (!is_status && !is_send && !is_platform && !receive && !historyRequest)
    return HttpResponse(404, {{"error", "not found"}});
  if (!Authorized(headers))
    return HttpResponse(401, {{"error", "unauthorized"}});

  if(receive) {
    json result;
    auto input=json::parse(body,nullptr,false);
    if(inbox::add(input,"local",result)!=200) return HttpResponse(400,{{"error","INVALID_MESSAGE"}});
    return HttpResponse(200,result);
  }
  if(historyRequest) {
    json list=json::array();
    for(auto& item:inbox::snapshot()) list.push_back(*item);
    return HttpResponse(200,{{"messages",std::move(list)}});
  }
  if (is_platform) {
    json result;
    int code=400;
    try { code=platform::forward(json::parse(body),result); } catch(const json::exception&) {}
    if(code!=200) result={{"error",code==403?"ACCOUNT_OR_GROUP_DENIED":code==503?"PLATFORM_OFFLINE":code==502?"UPSTREAM_UNCONFIRMED":"INVALID_GROUP_TEXT"}};
    return HttpResponse(code,result);
  }
  if (is_status) {
    json procs = json::array();
    for (const auto& p : FindWeComProcesses())
      procs.push_back({{"pid", p.pid},
                       {"exe_path", p.exe_path},
                       {"version", p.version}});
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return HttpResponse(200, {{"collector_version", wecom::kCollectorVersion},
                              {"platform",{{"enabled",!platform::origin.empty()},{"online",platform::online==1},
                                           {"groups",platform::groupCount.load()},{"send_enabled",false}}},
                              {"wecom_processes", procs},
                              {"helper", g_helper_state}});
  }

  // POST /api/v1/messages/send
  if(!platform::origin.empty()) return HttpResponse(501,{{"error","PLATFORM_SEND_UNAVAILABLE"}});
  json cmd;
  try {
    cmd = json::parse(body);
  } catch (...) {
    return HttpResponse(400, {{"error", "bad json"}});
  }
  if (!cmd.is_object() || !cmd.contains("request_id") || !cmd["request_id"].is_string() ||
      !cmd.contains("conversation_id") || !cmd["conversation_id"].is_string())
    return HttpResponse(400, {{"error", "expected string IDs"}});
  std::string request_id = cmd.value("request_id", "");
  if (request_id.empty() || cmd.value("conversation_id", "").empty())
    return HttpResponse(
        400, {{"error", "request_id and conversation_id required"}});

  cmd["type"] = wecom::kCmdSendMessage;
  if (!PipeSend(cmd))
    return HttpResponse(503, {{"request_id", request_id},
                              {"status", "failed"},
                              {"error_code", wecom::kErrHelperOffline}});

  std::unique_lock<std::mutex> lock(g_ack_mutex);
  bool got = g_ack_cv.wait_for(lock, std::chrono::seconds(15), [&] {
    return g_acks.count(request_id) > 0;
  });
  if (!got)
    return HttpResponse(504, {{"request_id", request_id},
                              {"status", "failed"},
                              {"error_code", wecom::kErrTimeout}});
  json ack = g_acks[request_id];
  g_acks.erase(request_id);
  return HttpResponse(200, ack);
}

void HttpServerLoop() {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<u_short>(g_cfg.http_port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(server, 16) != 0) {
    httpState = -1;
    closesocket(server);
    WSACleanup();
    Log("本地接口启动失败，请检查端口 " +
        std::to_string(g_cfg.http_port));
    return;
  }
  httpState = 1;
  Log("本地接口已启动  127.0.0.1:" + std::to_string(g_cfg.http_port));
  while (g_running) {
    SOCKET client = accept(server, nullptr, nullptr);
    if (client == INVALID_SOCKET) continue;
    if (activeClients >= 32) { closesocket(client); continue; }
    ++activeClients;
    try { std::thread([client] {
      try {
      DWORD timeout = 5000;
      setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
      setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
      std::string request;
      char buf[8192];
      int n;
      size_t content_length = 0;
      bool complete = false;
      while ((n = recv(client, buf, sizeof(buf), 0)) > 0) {
        request.append(buf, n);
        auto header_end = request.find("\r\n\r\n");
        if (header_end == std::string::npos && request.size() <= 16384) continue;
        if (header_end > 16384) break;
        auto headerNames=request.substr(0,header_end);
        for(auto& c:headerNames) if(c>='A' && c<='Z') c+=('a'-'A');
        auto cl = headerNames.find("\r\ncontent-length:");
        if (cl != std::string::npos && cl < header_end) {
          auto start = request.find_first_not_of(" \t", cl+17);
          auto end = request.find("\r\n", cl+17);
          if (start >= end) break;
          auto r = std::from_chars(request.data()+start, request.data()+end, content_length);
          if (r.ec != std::errc{} || r.ptr != request.data()+end || content_length > 1048576) break;
        }
        if (request.size() >= header_end + 4 + content_length) {
          request.resize(header_end + 4 + content_length);
          complete = true; break;
        }
      }
      std::string response = complete ? HandleHttp(request) : HttpResponse(400, {{"error", "invalid request"}});
      for (size_t pos=0; pos<response.size();) {
        int sent=send(client,response.data()+pos,static_cast<int>(response.size()-pos),0);
        if(sent<=0) break;
        pos+=sent;
      }
      } catch (...) { Log("接口请求处理失败"); }
      closesocket(client);
      --activeClients;
    }).detach(); } catch (...) { closesocket(client); --activeClients; }
  }
  closesocket(server);
  WSACleanup();
}

// helper.dll 已嵌入本 exe：释放到临时目录后注入，发布物单文件。
std::string ExtractEmbeddedHelper() {
  const void* data = kEmbeddedHelperDll;
  DWORD size = kEmbeddedHelperDllSize;
  if (size == 0) return {};

  char temp[MAX_PATH] = {};
  if (!GetTempPathA(MAX_PATH, temp)) return {};
  std::string dir = std::string(temp) + "wecom-reception";
  CreateDirectoryA(dir.c_str(), nullptr);
  std::string path = dir + "\\wecom-reception-helper.dll";
  HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  DWORD written = 0;
  BOOL ok = WriteFile(f, data, size, &written, nullptr);
  CloseHandle(f);
  return ok && written == size ? path : std::string();
}

void PrintUsage() {
  printf(
      "WeCom-Reception collector %s\n"
      "usage: wecom-reception-collector.exe [--port 18080] [--token <token>]\n"
      "       [--callback-url http://127.0.0.1:8080/wecom/event]\n"
      "       [--helper <path-to-helper.dll>] [--no-inject] [--local-only]\n",
      wecom::kCollectorVersion);
}

// ---------- 图形界面（Win32 原生窗口，无框架） ----------
void InjectAll();
#include "dashboard.inc"
}  // namespace

int main(int argc, char** argv) {
  bool no_gui = false;
#ifdef RECEPTION_LOCAL_ONLY
  bool localOnly=true;
#else
  bool localOnly=false;
#endif
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto next = [&]() { return i + 1 < argc ? argv[++i] : ""; };
    if (arg == "--port") g_cfg.http_port = atoi(next());
    else if (arg == "--token") g_cfg.token = next();
    else if (arg == "--callback-url") g_cfg.callback_url = next();
    else if (arg == "--helper") g_cfg.helper_path = next();
    else if (arg == "--no-inject") g_cfg.inject = false;
    else if (arg == "--no-gui") no_gui = true;
    else if (arg == "--local-only") localOnly=true;
    else if (arg == "--help" || arg == "-h") { PrintUsage(); return 0; }
  }
  if (g_cfg.token.empty()) g_cfg.token = RandomToken();
  if (g_cfg.token.empty() || g_cfg.token.find_first_of("\r\n") != std::string::npos ||
      g_cfg.http_port < 1 || g_cfg.http_port > 65535) return 2;
  // Platform mode only accepts authorized local submissions, independent of the diagnostic pipe.
  auto backend=localOnly?std::string():platform::env("WECOM_PLATFORM_URL");
  if (localOnly || !backend.empty()) {
    bool valid=localOnly;
    try { if(!localOnly) valid=platform::setup(backend); } catch (const json::exception&) {}
    if (!valid || !g_cfg.callback_url.empty()) {
      if(!no_gui) MessageBoxW(nullptr,L"请检查平台地址和群映射，平台模式不能同时指定旧回调。",L"平台配置错误",MB_ICONWARNING);
      return 2;
    }
    g_cfg.inject=false;
    std::thread(HttpServerLoop).detach();
    while(httpState==0) Sleep(10);
    if(httpState<0) {
      if(!no_gui) MessageBoxW(nullptr,L"本地端口不可用，请退出其他采集器或更改端口。",L"平台启动失败",MB_ICONWARNING);
      return 3;
    }
    std::thread sync;
    if(!localOnly) sync=std::thread(platform::loop);
    else {ui::page=10;Log("已开启本地收件箱，不连接后台");}
    int result=0;
    if(no_gui) { while(g_running) Sleep(1000); }
    else result=RunGui();
    g_running=false; platform::wake.notify_all();if(sync.joinable()) sync.join();
    return result;
  }
  // 启动时先占用唯一管道，兼容没有单实例锁的旧版，避免覆盖运行中实例的配置。
  HANDLE firstPipe = CreateCollectorPipe();
  if (firstPipe == INVALID_HANDLE_VALUE) {
    DWORD error = GetLastError();
    std::wstring reason = error == ERROR_PIPE_BUSY
        ? L"采集器通信管道已被占用（231）。\n请先退出其他版本的 WeCom Reception，再重新启动。\n更换 HTTP 端口不能解决管道冲突。"
        : L"无法创建本地通信管道，Windows 错误码：" + std::to_wstring(error);
    if (no_gui) fwprintf(stderr, L"%ls\n", reason.c_str());
    else MessageBoxW(nullptr, reason.c_str(), L"WeCom Reception · 启动失败", MB_OK | MB_ICONWARNING);
    return static_cast<int>(error);
  }
  if (g_cfg.inject && g_cfg.helper_path.empty()) {
    g_cfg.helper_path = ExtractEmbeddedHelper();
    if (g_cfg.helper_path.empty())
      g_cfg.helper_path = ExeDir() + "\\wecom-reception-helper.dll";
  }

  // 令牌写到 helper 同目录，helper 注入后读取并在 hello 中回传校验
  if (g_cfg.inject) {
    std::string dir = g_cfg.helper_path.substr(
        0, g_cfg.helper_path.find_last_of("\\/"));
    std::string token_path = dir + "\\" + wecom::kTokenFileName;
    HANDLE f = CreateFileA(token_path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(f, g_cfg.token.data(),
                static_cast<DWORD>(g_cfg.token.size()), &written, nullptr);
      CloseHandle(f);
    }
  }

  Log(std::string("WeCom-Reception collector ") + wecom::kCollectorVersion);
  if (!g_cfg.inject) Log("仅监控模式 · 未启动客户端组件");
  if (!g_cfg.callback_url.empty()) callbackWorker = std::thread(CallbackLoop);

  std::thread(PipeServerLoop, firstPipe).detach();
  std::thread(HttpServerLoop).detach();

  if (g_cfg.inject) std::thread(InjectAll).detach();

  if (no_gui) {
    Log("running; Ctrl+C to exit");
    while (g_running) Sleep(1000);
    return 0;
  }
  int result = RunGui();
  g_running = false;
  callbackCv.notify_all();
  if (callbackWorker.joinable()) callbackWorker.join();
  return result;
}

namespace {
void InjectAll() {
  Sleep(300);  // 等管道建好再注入
  auto procs = FindWeComProcesses();
  if (procs.empty()) {
    Log("未检测到企业微信，请先启动并登录");
    return;
  }
  for (const auto& p : procs) {
    Log("found WXWork.exe pid=" + std::to_string(p.pid) +
         " version=" + p.version);
    InjectHelper(p.pid, g_cfg.helper_path);
  }
}
}  // namespace
