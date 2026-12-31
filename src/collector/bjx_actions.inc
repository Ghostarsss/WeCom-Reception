namespace bjx {
namespace fs=std::filesystem;
#include "zip_names.inc"
struct Failure {std::wstring message;};
using Transport=json(*)(int,const json&);
// Inspect local listener metadata only. Never try requests against a range of ports.
int instancePort() {
  DWORD size=0;
  if(GetExtendedTcpTable(nullptr,&size,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0)!=ERROR_INSUFFICIENT_BUFFER) return 0;
  std::vector<BYTE> storage(size);
  if(GetExtendedTcpTable(storage.data(),&size,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0)!=NO_ERROR) return 0;
  auto table=reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(storage.data());
  int candidate=0;
  for(DWORD i=0;i<table->dwNumEntries;++i) {
    const auto& row=table->table[i];int p=ntohs((u_short)row.dwLocalPort);
    if(row.dwLocalAddr!=htonl(INADDR_LOOPBACK) || p<1025 || p>10000 || p==g_cfg.http_port) continue;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,row.dwOwningPid);
    if(!process) continue;
    wchar_t path[MAX_PATH]{};DWORD count=MAX_PATH;
    BOOL ok=QueryFullProcessImageNameW(process,0,path,&count);CloseHandle(process);
    const auto name=wcsrchr(path,L'\\');
    if(!ok || !name || _wcsicmp(name+1,L"WXWork.exe")) continue;
    if(candidate && candidate!=p) return 0;
    candidate=p;
  }
  return candidate;
}
json post(int port,const json& body) {
  if(port<1025 || port>10000 || port==g_cfg.http_port) throw Failure{L"请核对北极熊实例端口（1025–10000）"};
  platform::Internet session{WinHttpOpen(L"WeCom-Reception",WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0)};
  if(!session.h || !WinHttpSetTimeouts(session.h,3000,3000,8000,20000)) throw Failure{L"初始化本机请求失败"};
  platform::Internet conn{WinHttpConnect(session.h,L"127.0.0.1",(INTERNET_PORT)port,0)};
  if(!conn.h) throw Failure{L"无法连接北极熊实例"};
  platform::Internet req{WinHttpOpenRequest(conn.h,L"POST",L"/api",nullptr,nullptr,nullptr,0)};
  DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER,status=0,len=sizeof(status);
  auto bytes=body.dump(); DWORD n=(DWORD)bytes.size();
  auto label=L"端口 "+std::to_wstring(port)+L" · 接口 "+std::to_wstring(number(body,"type"))+L"：";
  auto fail=[&](const wchar_t* stage,DWORD error) {
    if(error==ERROR_WINHTTP_CANNOT_CONNECT) throw Failure{label+L"连接失败，请在「发送群消息」核对企微管理中的 HTTP 端口"};
    throw Failure{label+stage+(error==ERROR_WINHTTP_TIMEOUT?L"超时":L"失败")+L"（"+std::to_wstring(error)+L"）"};
  };
  if(!req.h || !WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy))) fail(L"创建请求",GetLastError());
  if(!WinHttpSendRequest(req.h,L"Content-Type: application/json; charset=utf-8\r\n",-1,bytes.data(),n,n,0)) fail(L"提交请求",GetLastError());
  if(!WinHttpReceiveResponse(req.h,nullptr)) fail(L"等待响应",GetLastError());
  if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&status,&len,nullptr)) fail(L"读取状态",GetLastError());
  if(status!=200) throw Failure{label+L"HTTP "+std::to_wstring(status)};
  std::string response; char buffer[8192];
  for(;;) {
    DWORD read=0;
    if(!WinHttpReadData(req.h,buffer,sizeof(buffer),&read)) fail(L"读取响应",GetLastError());
    if(!read) break;
    response.append(buffer,read);if(response.size()>4194304) throw Failure{L"响应过大"};
  }
  auto result=json::parse(response,nullptr,false);
  if(result.is_discarded()) throw Failure{label+L"响应不是有效 JSON，请核对实例端口"};
  return result;
}
json checked(const json& r) {
  if(!r.is_object()) throw Failure{L"无法确认接口结果"};
  bool known=false;
  for(auto field:{"errno","errcode","code"}) if(r.contains(field)) {
    auto code=number(r,field);
    if(code!=0 && !(strcmp(field,"code")==0 && code==200 && r.value("success",false)))
      throw Failure{L"接口业务码："+std::to_wstring(code)};
    known=true;
  }
  if(r.contains("success")) {if(r["success"]!=true) throw Failure{L"接口返回失败"};known=true;}
  if(!known) throw Failure{L"无法确认接口结果"};
  return r.contains("data")?r.at("data"):json();
}
std::string account(int port,Transport call) {
  auto data=checked(call(port,{{"type",1002}}));
  auto who=id(data,"user_id");if(who.empty()) who=id(data,"wxid");
  if(who.empty() || who.size()>128 || who.find_first_of("\r\n\t")!=who.npos || who.find('\0')!=who.npos) throw Failure{L"无法核对登录账号"};
  return who;
}
struct Group {std::string key,name;};
struct Directory {int port=0;std::string who;std::vector<Group> groups;};
Directory load(int port,Transport call=post) {
  Directory result{port,account(port,call),{}};std::set<std::string> seen;
  for(int page=1;page<=200;++page) {
    auto data=checked(call(port,{{"type",2002},{"page_num",page},{"page_size",50}}));
    auto& list=data.at("list");if(!list.is_array()) throw Failure{L"群列表格式异常"};
    auto start=seen.size();
    for(auto& group:list) {
      auto key=id(group,"chat_room_id");std::string name;
      auto nick=group.find("nick_name");
      if(nick!=group.end()) {
        const json* value=&*nick;
        if(value->is_object() && value->contains("utf8")) value=&value->at("utf8");
        if(value->is_string()) name=value->get<std::string>();
      }
      if(name.size()>1024 || name.find_first_of("\r\n\t\0",0,4)!=name.npos) name.clear();
      if(key.empty() || key.size()>256 || key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_@.:-")!=key.npos) continue;
      if(seen.insert(key).second) result.groups.push_back({key,name.empty()?"未命名群":name});
    }
    auto pages=number(data,"total_page");
    if(list.empty() || seen.size()==start || (pages>=0?page>=pages:list.size()<50)) break;
  }
  return result;
}
void sendText(const Directory& d,size_t index,const std::string& text,Transport call=post) {
  if(index>=d.groups.size() || text.find_first_not_of(" \t\r\n")==text.npos) throw Failure{L"请选择群并输入正文"};
  if(account(d.port,call)!=d.who) throw Failure{L"登录账号已改变，请刷新群列表"};
  checked(call(d.port,{{"type",3000},{"user_id",d.groups[index].key},{"msg",text}}));
}
std::wstring suffix(const json& m) {
  if(m["msg_type"]=="image") return L".jpg";
  if(m["msg_type"]=="video") return L".mp4";
  auto name=m.value("file_name","");auto dot=name.rfind('.');
  if(dot==name.npos || name.size()-dot>10) return L".bin";
  auto ext=name.substr(dot);for(auto& c:ext) if(c>='A' && c<='Z') c+='a'-'A';
  static const std::set<std::string> safe={".pdf",".txt",".csv",".docx",".xlsx",".pptx",".doc",".xls",".ppt",".zip",".rar",".7z",".jpg",".jpeg",".png",".gif",".mp4",".mp3",".wav",".mov",".webp"};
  return safe.count(ext)?std::wstring(ext.begin(),ext.end()):L".bin";
}
fs::path download(int port,inbox::Item item,Transport call=post,fs::path folder={}) {
  auto& m=*item;auto payload=inbox::attachment(m.at("id").get<uint64_t>());
  if(payload.is_null()) throw Failure{L"附件信息缺失，或消息已移出收件箱"};
  if(account(port,call)!=m.at("account_id")) throw Failure{L"附件账号不匹配，请先在群消息窗口选择正确实例端口"};
  if(payload["type"]==9004 && payload.at("url").get<std::string>().rfind("https://",0)!=0) throw Failure{L"不支持的资源地址"};
  if(folder.empty()) {
    PWSTR base=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_Downloads,0,nullptr,&base))) throw Failure{L"无法定位下载目录"};
    folder=fs::path(base)/L"WeCom-Reception";CoTaskMemFree(base);
  }
  fs::create_directories(folder);
  auto token=RandomToken();if(token.empty()) throw Failure{L"无法生成文件名"};
  auto stem=std::string("attachment-")+token.substr(0,16);
  std::wstring label;
  if(m.contains("file_name")) {
    auto name=fs::u8path(m.at("file_name").get<std::string>()).stem().wstring();
    for(auto ch:name) {
      if(label.size()>=48) break;
      if((ch>=L'一' && ch<=L'鿿') || (ch>=L'a' && ch<=L'z') || (ch>=L'A' && ch<=L'Z') || (ch>=L'0' && ch<=L'9') || ch==L'-' || ch==L'_') label+=ch;
    }
  }
  auto partial=folder/(stem+".part");auto final=folder/(std::wstring(stem.begin(),stem.end())+(label.empty()?L"":L"-"+label)+suffix(m));
  if(fs::exists(partial)||fs::exists(final)) throw Failure{L"文件名冲突"};
  payload["save_path"]=partial.u8string();
  checked(call(port,payload));
  auto expected=payload.at("size").get<uint64_t>();
  for(int i=0;i<240 && g_running;++i) {
    std::error_code ec;
    if(fs::file_size(partial,ec)==expected && !ec && MoveFileW(partial.c_str(),final.c_str())) return final;
    Sleep(250);
  }
  throw Failure{L"未确认完整文件，已停止等待。请检查下载目录中的 .part 文件"};
}
} // namespace bjx
