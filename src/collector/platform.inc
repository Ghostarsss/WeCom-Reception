// Outbound-only adapter for wechat-message-platform /api/ingest.
namespace platform {
std::string origin, account, instance, key;
std::atomic<int64_t> lastPosition{0};
std::wstring host, credentialName;
INTERNET_PORT port=0;
bool secure=false;
std::atomic<int> online{0}, groupCount{0};
std::mutex mutex, wakeMutex;
std::condition_variable wake;
std::map<std::string,std::string> routes;
std::set<std::string> allowed;
std::chrono::steady_clock::time_point validUntil;

std::string env(const char* name) {
  char* value=nullptr; size_t length=0;
  _dupenv_s(&value,&length,name);
  std::string result=value?value:""; free(value); return result;
}
struct Internet {
  HINTERNET h;
  ~Internet(){ if(h) WinHttpCloseHandle(h); }
};
json request(const wchar_t* path, const json& body=nullptr, bool bind=false) {
  Internet session{WinHttpOpen(L"WeCom-Reception",WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0)};
  if(!session.h || !WinHttpSetTimeouts(session.h,3000,3000,5000,5000)) throw std::runtime_error("session");
  Internet connection{WinHttpConnect(session.h,host.c_str(),port,0)};
  if(!connection.h) throw std::runtime_error("connect");
  Internet req{WinHttpOpenRequest(connection.h,body.is_null()?L"GET":L"POST",path,nullptr,nullptr,nullptr,
      secure?WINHTTP_FLAG_SECURE:0)};
  DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  if(!req.h || !WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy))) throw std::runtime_error("redirect");
  std::wstring headers=L"Content-Type: application/json; charset=utf-8\r\n";
  if(!bind) headers+=L"X-Ingest-Key: "+std::wstring(key.begin(),key.end())+L"\r\n";
  std::string bytes=body.is_null()?"":body.dump(); DWORD n=static_cast<DWORD>(bytes.size());
  DWORD code=0,len=sizeof(code);
  if(!WinHttpSendRequest(req.h,headers.c_str(),(DWORD)headers.size(),n?bytes.data():nullptr,n,n,0) ||
     !WinHttpReceiveResponse(req.h,nullptr) || !WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
         nullptr,&code,&len,nullptr)) throw std::runtime_error("network");
  if(code!=200) { Log("平台请求失败 HTTP "+std::to_string(code)); throw std::runtime_error("http"); }
  std::string response; char buffer[8192];
  for(;;) {
    DWORD read=0;
    if(!WinHttpReadData(req.h,buffer,sizeof(buffer),&read)) throw std::runtime_error("read");
    if(!read) break;
    response.append(buffer,read);
    if(response.size()>1048576) throw std::runtime_error("size");
  }
  return json::parse(response);
}

bool setup(const std::string& url) {
  origin=url;
  if(!origin.empty() && origin.back()=='/') origin.pop_back();
  if(origin.empty() || origin.size()>512 || origin.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.:/")!=std::string::npos) return false;
  std::wstring w(origin.begin(),origin.end()); URL_COMPONENTS u{};u.dwStructSize=sizeof(u);
  u.dwHostNameLength=u.dwUrlPathLength=u.dwUserNameLength=u.dwPasswordLength=DWORD(-1);
  if(!WinHttpCrackUrl(w.c_str(),0,0,&u) || !u.dwHostNameLength || u.dwUrlPathLength || u.dwUserNameLength || u.dwPasswordLength) return false;
  host.assign(u.lpszHostName,u.dwHostNameLength);port=u.nPort;secure=u.nScheme==INTERNET_SCHEME_HTTPS;
  if(!secure && !(u.nScheme==INTERNET_SCHEME_HTTP && (host==L"127.0.0.1" || host==L"localhost"))) return false;
  auto mapping=env("WECOM_GROUP_MAP");
  if(!mapping.empty()) routes=json::parse(mapping).get<decltype(routes)>();
  std::set<std::string> targets;
  for(const auto& pair:routes) {
    auto& id=pair.second;
    if(pair.first.empty() || id.size()<=9 || id.size()>191 || id.substr(id.size()-9)!="@chatroom" || !targets.insert(id).second) return false;
  }
  credentialName=L"WeComReception/"+w;
  return true;
}

bool credentials() {
  auto code=env("WECOM_BIND_CODE");
  json data;
  if(!code.empty()) {
    data=request(L"/api/ingest/bind",{{"code",code}},true);
  } else {
    PCREDENTIALW stored=nullptr;
    if(!CredReadW(credentialName.c_str(),CRED_TYPE_GENERIC,0,&stored)) return false;
    std::string bytes((char*)stored->CredentialBlob,stored->CredentialBlobSize);CredFree(stored);
    data=json::parse(bytes);
  }
  key=data.at("key").get<std::string>(); account=data.at("account_id").get<std::string>();
  instance=data.at("source_instance").get<std::string>();
  if(account.empty() || instance.empty() || key.empty() || !std::all_of(key.begin(),key.end(),[](unsigned char c){return c>=33 && c<=126;})) return false;
  if(!code.empty()) {
    std::string bytes=json{{"key",key},{"account_id",account},{"source_instance",instance}}.dump();
    CREDENTIALW item{};item.Type=CRED_TYPE_GENERIC;item.TargetName=credentialName.data();item.Persist=CRED_PERSIST_LOCAL_MACHINE;
    item.CredentialBlob=(BYTE*)bytes.data();item.CredentialBlobSize=(DWORD)bytes.size();
    if(!CredWriteW(&item,0)) return false;
  }
  return true;
}

void loop() {
  try { if(!credentials()) throw std::runtime_error("credential"); }
  catch(...) { online=-1; Log("平台绑定失败，请检查地址、一次性绑定码或 Windows 凭据"); return; }
  while(g_running) {
    try {
      auto cfg=request(L"/api/ingest/config");
      if(cfg.at("account_id")!=account || cfg.at("source_instance")!=instance) throw std::runtime_error("identity");
      auto groups=cfg.at("groups").get<std::set<std::string>>();
      auto ver=cfg.at("version").get<std::string>();
      json status={{"collector","WeCom-Reception"},{"version",wecom::kCollectorVersion},{"send_enabled",false},{"groups",groups.size()}};
      status["messages"]={{"state",groups.empty()?"WAITING_CONFIG":"CONNECTED"},{"position",lastPosition.load()}};
      status["events"]={{"state","DISABLED"}};
      auto ack=request(L"/api/ingest/heartbeat",{{"account_id",account},{"source_instance",instance},{"status",status}});
      if(ack.at("config_version")!=ver) throw std::runtime_error("stale");
      std::lock_guard<std::mutex> lock(mutex);
      allowed=std::move(groups);groupCount=(int)allowed.size();
      validUntil=std::chrono::steady_clock::now()+std::chrono::seconds(45);
      if(online.exchange(1)!=1) Log("消息平台已连接，采集范围同步完成");
    } catch(...) {
      std::lock_guard<std::mutex> lock(mutex);allowed.clear();groupCount=0;
      if(online.exchange(-1)!=-1) Log("平台同步失败，已暂停上传，20 秒后重试");
    }
    std::unique_lock<std::mutex> lock(wakeMutex);
    wake.wait_for(lock,std::chrono::seconds(20),[]{return !g_running;});
  }
}

// Synchronous acknowledgement: no local cursor is advanced on a timeout.
int forward(const json& msg,json& result) {
  if(!msg.is_object() || msg.value("conversation_type","")!="group" || msg.value("msg_type","")!="text") return 400;
  for(auto field:{"account_id","conversation_id","msg_id","sender_id","content"})
    if(!msg.contains(field) || !msg[field].is_string() || msg[field].get_ref<const std::string&>().empty()) return 400;
  for(auto field:{"position","timestamp"})
    if(!msg.contains(field) || !msg[field].is_number_integer() || msg[field].get<int64_t>()<=0) return 400;
  auto pos=msg["position"].get<int64_t>(); auto ts=msg["timestamp"].get<int64_t>();
  if(ts>253402300799LL) return 400;
  std::tm utc{};char stamp[32];
  if(_gmtime64_s(&utc,&ts) || !strftime(stamp,sizeof(stamp),"%Y-%m-%dT%H:%M:%SZ",&utc)) return 400;
  std::string group=msg["conversation_id"].get<std::string>();
  if(!routes.empty()) {
    auto it=routes.find(group);
    if(it==routes.end()) return 403;
    group=it->second;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    if(online!=1 || std::chrono::steady_clock::now()>=validUntil) return 503;
    if(msg["account_id"]!=account || !allowed.count(group)) return 403;
  }
  json payload={{"account_id",account},{"observed_at",stamp},{"route",{{"conversation",group}}},
                {"message",{{"native_message_id",msg["msg_id"]},{"text",msg["content"]},{"message_type",1}}}};
  json row={{"position",pos},{"message_type",1},{"author",{{"id",msg["sender_id"]},{"source","wecom"}}},{"payload",payload}};
  try {
    auto ack=request(L"/api/ingest/messages",{{"account_id",account},{"source_instance",instance},{"position",pos},{"event",row}});
    auto outcome=ack.at("outcome").get<std::string>();
    if(ack.at("position")!=pos || (outcome!="STORED" && outcome!="DUPLICATE" && outcome!="SKIPPED" && outcome!="QUARANTINED")) return 502;
    result={{"position",pos},{"outcome",outcome},{"reason",ack.value("reason","")}};
    auto previous=lastPosition.load();
    while(previous<pos && !lastPosition.compare_exchange_weak(previous,pos)) {}
    Log("平台消息回执："+outcome);return 200;
  } catch(...) { return 502; }
}
} // namespace platform
