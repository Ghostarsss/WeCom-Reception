// wecom-reception-collector.exe
// 采集端：检测并注入企业微信、管理 helper 的 IPC 管道、
// 对 Java 后台提供 HTTP 接口（状态查询 / 发送消息），事件回调推送后台。

#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <winhttp.h>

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

HWND g_main_window = nullptr;
HWND g_log_edit = nullptr;
HWND g_status_label = nullptr;
constexpr UINT WM_APP_LOG = WM_USER + 1;

void Log(const std::string& msg) {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char line[8192];
  snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s", st.wHour, st.wMinute,
           st.wSecond, msg.c_str());
  printf("%s\n", line);
  fflush(stdout);
  if (g_main_window) {
    auto* copy = new std::string(line);
    PostMessageA(g_main_window, WM_APP_LOG, 0,
                 reinterpret_cast<LPARAM>(copy));
  }
}

std::string ExeDir() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  std::string p(path);
  auto pos = p.find_last_of("\\/");
  return pos == std::string::npos ? std::string(".") : p.substr(0, pos);
}

std::string RandomToken() {
  char buf[64] = {};
  snprintf(buf, sizeof(buf), "%lx%lx%lx", GetTickCount(),
           static_cast<unsigned long>(GetCurrentProcessId()),
           static_cast<unsigned long>(rand()));
  return buf;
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
void PostCallback(const json& event) {
  if (g_cfg.callback_url.empty()) return;
  // 解析 http://host:port/path
  std::string url = g_cfg.callback_url;
  const std::string prefix = "http://";
  if (url.rfind(prefix, 0) != 0) {
    Log("callback: only http:// supported, skipped");
    return;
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
  if (!session) return;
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
      WinHttpSendRequest(req, wheaders.c_str(),
                         static_cast<DWORD>(wheaders.size()),
                         const_cast<char*>(body.data()),
                         static_cast<DWORD>(body.size()),
                         static_cast<DWORD>(body.size()), 0);
      WinHttpReceiveResponse(req, nullptr);
      WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(conn);
  }
  WinHttpCloseHandle(session);
}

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
  } else if (name == "command.ack") {
    {
      std::lock_guard<std::mutex> lock(g_ack_mutex);
      g_acks[event.value("request_id", "")] = event;
    }
    g_ack_cv.notify_all();
  }
  Log("event: " + event.dump());
  PostCallback(event);
}

void PipeServerLoop() {
  while (g_running) {
    HANDLE pipe = CreateNamedPipeA(
        wecom::kPipeName, PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0,
        nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
      Log("CreateNamedPipe failed, err=" + std::to_string(GetLastError()));
      Sleep(1000);
      continue;
    }
    Log("waiting for helper on pipe...");
    if (!ConnectNamedPipe(pipe, nullptr) &&
        GetLastError() != ERROR_PIPE_CONNECTED) {
      CloseHandle(pipe);
      continue;
    }
    {
      std::lock_guard<std::mutex> lock(g_pipe_write_mutex);
      g_pipe = pipe;
    }
    std::string buffer;
    char chunk[8192];
    while (g_running) {
      DWORD read = 0;
      if (!ReadFile(pipe, chunk, sizeof(chunk), &read, nullptr) || read == 0)
        break;
      buffer.append(chunk, read);
      size_t pos;
      while ((pos = buffer.find('\n')) != std::string::npos) {
        std::string line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);
        if (line.empty()) continue;
        try {
          OnHelperEvent(json::parse(line));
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
    Log("helper disconnected");
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
  }
}

// ---------- 极简 HTTP 服务（仅 127.0.0.1） ----------

std::string HttpResponse(int code, const json& body) {
  std::string payload = body.dump();
  return "HTTP/1.1 " + std::to_string(code) +
         " OK\r\nContent-Type: application/json\r\nContent-Length: " +
         std::to_string(payload.size()) +
         "\r\nConnection: close\r\n\r\n" + payload;
}

bool Authorized(const std::string& headers) {
  return headers.find("Authorization: Bearer " + g_cfg.token) !=
         std::string::npos;
}

std::string HandleHttp(const std::string& request) {
  auto header_end = request.find("\r\n\r\n");
  std::string headers = request.substr(0, header_end);
  std::string body = header_end == std::string::npos
                         ? ""
                         : request.substr(header_end + 4);

  bool is_status = headers.rfind("GET /api/v1/status", 0) == 0;
  bool is_send = headers.rfind("POST /api/v1/messages/send", 0) == 0;
  if (!is_status && !is_send)
    return HttpResponse(404, {{"error", "not found"}});
  if (!Authorized(headers))
    return HttpResponse(401, {{"error", "unauthorized"}});

  if (is_status) {
    json procs = json::array();
    for (const auto& p : FindWeComProcesses())
      procs.push_back({{"pid", p.pid},
                       {"exe_path", p.exe_path},
                       {"version", p.version}});
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return HttpResponse(200, {{"collector_version", wecom::kCollectorVersion},
                              {"wecom_processes", procs},
                              {"helper", g_helper_state}});
  }

  // POST /api/v1/messages/send
  json cmd;
  try {
    cmd = json::parse(body);
  } catch (...) {
    return HttpResponse(400, {{"error", "bad json"}});
  }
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
    Log("http bind/listen failed on port " +
        std::to_string(g_cfg.http_port));
    return;
  }
  Log("http listening on 127.0.0.1:" + std::to_string(g_cfg.http_port));
  while (g_running) {
    SOCKET client = accept(server, nullptr, nullptr);
    if (client == INVALID_SOCKET) continue;
    std::thread([client] {
      std::string request;
      char buf[8192];
      int n;
      size_t content_length = 0;
      while ((n = recv(client, buf, sizeof(buf), 0)) > 0) {
        request.append(buf, n);
        auto header_end = request.find("\r\n\r\n");
        if (header_end == std::string::npos) continue;
        auto cl = request.find("Content-Length:");
        if (cl != std::string::npos && cl < header_end)
          content_length = atoi(request.c_str() + cl + 15);
        if (request.size() >= header_end + 4 + content_length) break;
      }
      std::string response = HandleHttp(request);
      send(client, response.data(), static_cast<int>(response.size()), 0);
      closesocket(client);
    }).detach();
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
      "       [--helper <path-to-helper.dll>] [--no-inject]\n",
      wecom::kCollectorVersion);
}

// ---------- 图形界面（Win32 原生窗口，无框架） ----------

void InjectAll();  // 定义在 main 之后

std::string StatusText() {
  auto procs = FindWeComProcesses();
  std::string text = "企业微信：";
  if (procs.empty()) {
    text += "未运行（请先启动并登录）";
  } else {
    for (const auto& p : procs)
      text += "pid=" + std::to_string(p.pid) + " 版本 " + p.version + "  ";
  }
  std::lock_guard<std::mutex> lock(g_state_mutex);
  text += "\r\nhelper：";
  if (g_helper_state.value("connected", false)) {
    text += "已连接，企微版本 " +
            g_helper_state.value("wecom_version", std::string("?")) +
            (g_helper_state.value("hooks_ready", false)
                 ? "，Hook 已启用"
                 : "，诊断模式（Hook 点待定位）");
  } else {
    text += "未连接";
  }
  text += "\r\nHTTP 接口：127.0.0.1:" + std::to_string(g_cfg.http_port) +
          "  令牌：" + g_cfg.token;
  return text;
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wparam,
                             LPARAM lparam) {
  switch (msg) {
    case WM_APP_LOG: {
      auto* text = reinterpret_cast<std::string*>(lparam);
      if (g_log_edit && text) {
        int len = GetWindowTextLengthA(g_log_edit);
        SendMessageA(g_log_edit, EM_SETSEL, len, len);
        std::string append = *text + "\r\n";
        SendMessageA(g_log_edit, EM_REPLACESEL, FALSE,
                     reinterpret_cast<LPARAM>(append.c_str()));
        SendMessageA(g_log_edit, EM_SCROLLCARET, 0, 0);
      }
      delete text;
      return 0;
    }
    case WM_TIMER:
      if (g_status_label)
        SetWindowTextA(g_status_label, StatusText().c_str());
      return 0;
    case WM_COMMAND:
      if (LOWORD(wparam) == 1001) {  // 重新注入
        std::thread(InjectAll).detach();
      } else if (LOWORD(wparam) == 1002) {  // 复制令牌
        if (OpenClipboard(hwnd)) {
          EmptyClipboard();
          HGLOBAL mem =
              GlobalAlloc(GMEM_MOVEABLE, g_cfg.token.size() + 1);
          if (mem) {
            memcpy(GlobalLock(mem), g_cfg.token.c_str(),
                   g_cfg.token.size() + 1);
            GlobalUnlock(mem);
            SetClipboardData(CF_TEXT, mem);
          }
          CloseClipboard();
          Log("令牌已复制到剪贴板");
        }
      }
      return 0;
    case WM_SIZE: {
      int w = LOWORD(lparam), h = HIWORD(lparam);
      if (g_status_label) MoveWindow(g_status_label, 12, 10, w - 24, 64, TRUE);
      if (g_log_edit) MoveWindow(g_log_edit, 12, 82, w - 24, h - 130, TRUE);
      HWND btn1 = GetDlgItem(hwnd, 1001);
      HWND btn2 = GetDlgItem(hwnd, 1002);
      if (btn1) MoveWindow(btn1, 12, h - 40, 110, 30, TRUE);
      if (btn2) MoveWindow(btn2, 132, h - 40, 110, 30, TRUE);
      return 0;
    }
    case WM_DESTROY:
      g_running = false;
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcA(hwnd, msg, wparam, lparam);
}

int RunGui() {
  HINSTANCE inst = GetModuleHandleA(nullptr);
  WNDCLASSA wc = {};
  wc.lpfnWndProc = MainWndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = "WeComReceptionMain";
  RegisterClassA(&wc);

  std::string title =
      std::string("WeCom-Reception 企业微信接收器 v") +
      wecom::kCollectorVersion;
  g_main_window = CreateWindowExA(
      0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 860, 560, nullptr, nullptr, inst, nullptr);
  if (!g_main_window) return 1;

  HFONT font = CreateFontA(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                           DEFAULT_PITCH, "Microsoft YaHei UI");
  g_status_label = CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE,
                                   12, 10, 820, 64, g_main_window, nullptr,
                                   inst, nullptr);
  g_log_edit = CreateWindowExA(
      WS_EX_CLIENTEDGE, "EDIT", "",
      WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
          ES_AUTOVSCROLL,
      12, 82, 820, 420, g_main_window, nullptr, inst, nullptr);
  HWND btn1 = CreateWindowExA(0, "BUTTON", "重新注入",
                              WS_CHILD | WS_VISIBLE, 12, 512, 110, 30,
                              g_main_window,
                              reinterpret_cast<HMENU>(1001), inst, nullptr);
  HWND btn2 = CreateWindowExA(0, "BUTTON", "复制令牌",
                              WS_CHILD | WS_VISIBLE, 132, 512, 110, 30,
                              g_main_window,
                              reinterpret_cast<HMENU>(1002), inst, nullptr);
  for (HWND child : {g_status_label, g_log_edit, btn1, btn2})
    SendMessageA(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

  SetTimer(g_main_window, 1, 1000, nullptr);
  ShowWindow(g_main_window, SW_SHOW);
  UpdateWindow(g_main_window);
  SetWindowTextA(g_status_label, StatusText().c_str());

  MSG msg;
  while (GetMessageA(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageA(&msg);
  }
  return 0;
}


}  // namespace

int main(int argc, char** argv) {
  srand(static_cast<unsigned>(time(nullptr)));
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto next = [&]() { return i + 1 < argc ? argv[++i] : ""; };
    if (arg == "--port") g_cfg.http_port = atoi(next());
    else if (arg == "--token") g_cfg.token = next();
    else if (arg == "--callback-url") g_cfg.callback_url = next();
    else if (arg == "--helper") g_cfg.helper_path = next();
    else if (arg == "--no-inject") g_cfg.inject = false;
    else if (arg == "--help" || arg == "-h") { PrintUsage(); return 0; }
  }
  if (g_cfg.token.empty()) g_cfg.token = RandomToken();
  if (g_cfg.helper_path.empty()) {
    g_cfg.helper_path = ExtractEmbeddedHelper();
    if (g_cfg.helper_path.empty())
      g_cfg.helper_path = ExeDir() + "\\wecom-reception-helper.dll";
  }

  // 令牌写到 helper 同目录，helper 注入后读取并在 hello 中回传校验
  {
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
  Log("token: " + g_cfg.token);
  Log("helper: " + g_cfg.helper_path);

  std::thread(PipeServerLoop).detach();
  std::thread(HttpServerLoop).detach();

  bool no_gui = false;
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]) == "--no-gui") no_gui = true;

  if (g_cfg.inject) std::thread(InjectAll).detach();

  if (no_gui) {
    Log("running; Ctrl+C to exit");
    while (g_running) Sleep(1000);
    return 0;
  }
  return RunGui();
}

namespace {
void InjectAll() {
  Sleep(300);  // 等管道建好再注入
  auto procs = FindWeComProcesses();
  if (procs.empty()) {
    Log("WXWork.exe not found; start WeCom first, then click 重新注入");
    return;
  }
  for (const auto& p : procs) {
    Log("found WXWork.exe pid=" + std::to_string(p.pid) +
        " version=" + p.version + " path=" + p.exe_path);
    InjectHelper(p.pid, g_cfg.helper_path);
  }
}
}  // namespace
