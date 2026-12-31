// Native group picker and asynchronous operations, owned by the GUI thread.
namespace actions {
HWND panel=nullptr,portEdit=nullptr,combo=nullptr,body=nullptr,status=nullptr;
HFONT font=nullptr;
int port=0;
bjx::Directory directory;
std::map<uint64_t,bjx::fs::path> files;
struct Outcome {
  std::wstring message;
  bjx::Directory groups;
  bjx::fs::path file;
  uint64_t id=0;
  bool sent=false;
  int verified=0;
};
std::future<Outcome> job;
std::wstring readText(HWND h) {
  std::wstring s(GetWindowTextLengthW(h)+1,L'\0');s.resize(GetWindowTextW(h,s.data(),(int)s.size()));return s;
}
std::string utf8(const std::wstring& s) {
  int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0,nullptr,nullptr);
  std::string out(n,' ');if(n) WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),out.data(),n,nullptr,nullptr);
  return out;
}
void controls(bool ready) {
  if(!panel) return;
  for(int k:{1,2,3,4,5,6}) EnableWindow(GetDlgItem(panel,k),ready);
}
template<class F> void start(F fn,bool sending=false,bool downloading=false) {
  if(job.valid()) return;
  controls(false);
  if(!downloading && panel && IsWindowVisible(panel)) SetWindowTextW(status,L"正在处理，请稍候…");
  try {
    job=std::async(std::launch::async,[fn,sending] {
      Outcome out;
      try {fn(out);return out;}
      catch(const bjx::Failure& e) {out.message=e.message;}
      catch(...) {out.message=L"接口响应或文件处理异常";}
      if(sending) out.message+=L"。请先核对群聊，勿重复发送";
      return out;
    });
  } catch(...) {controls(true);MessageBoxW(panel,L"无法启动任务",L"操作失败",MB_ICONWARNING);}
}
void poll(HWND owner) {
  if(!job.valid() || job.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
  auto out=job.get();controls(true);
  if(out.verified) port=out.verified;
  if(!out.file.empty()) files[out.id]=out.file;
  if(panel && !out.groups.who.empty()) {
    directory=std::move(out.groups);port=directory.port;
    SendMessageW(combo,LB_RESETCONTENT,0,0);
    for(size_t i=0;i<directory.groups.size();++i) {
      auto& g=directory.groups[i];
      auto label=wide(g.name+"  ·  "+g.key);
      auto row=SendMessageW(combo,LB_ADDSTRING,0,(LPARAM)label.c_str());
      if(row<0 || SendMessageW(combo,LB_SETITEMDATA,row,i)==LB_ERR) {
        SendMessageW(combo,LB_RESETCONTENT,0,0);directory.groups.clear();break;
      }
    }
    out.message=L"账号 "+wide(directory.who)+L"  ·  共 "+std::to_wstring(directory.groups.size())+L" 个群，请选择目标群";
    if(directory.groups.empty()) out.message=L"未加载到可选群，请核对当前账号和北极熊群列表。";
  }
  if(!out.id && panel && IsWindowVisible(panel)) {
    if(out.sent) SetWindowTextW(body,L"");
    SetWindowTextW(status,out.message.c_str());
  } else if(!out.file.empty()) {
    feedback=out.message.empty()?L"已下载，可查看或定位文件":out.message;expires=GetTickCount64()+5000;
  } else MessageBoxW(owner,out.message.c_str(),L"操作结果",MB_OK);
  InvalidateRect(owner,nullptr,FALSE);
}
LRESULT CALLBACK procedure(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
  if(msg==WM_CLOSE) {if(!job.valid()) ShowWindow(h,SW_HIDE);return 0;}
  if(msg==WM_COMMAND && HIWORD(wp)==BN_CLICKED && !job.valid()) {
    BOOL valid=FALSE;auto p=GetDlgItemInt(h,1,&valid,FALSE);
    if(!valid || p<1025 || p>10000 || p==(UINT)g_cfg.http_port) {SetWindowTextW(status,L"请输入北极熊实例端口（1025–10000）");return 0;}
    if(LOWORD(wp)==6) {
      if(directory.port!=(int)p) {directory={};SendMessageW(combo,LB_RESETCONTENT,0,0);}
      start([p](Outcome& out){auto who=bjx::account(p,bjx::post);out.message=L"已连接账号 "+wide(who)+L"，下载使用端口 "+std::to_wstring(p);out.verified=p;});
    } else if(LOWORD(wp)==2) {
      directory={};SendMessageW(combo,LB_RESETCONTENT,0,0);
      start([p](Outcome& out){out.groups=bjx::load(p);});
    } else if(LOWORD(wp)==5) {
      auto row=SendMessageW(combo,LB_GETCURSEL,0,0);
      auto idx=row==LB_ERR?SIZE_MAX:(size_t)SendMessageW(combo,LB_GETITEMDATA,row,0);
      auto text=readText(body);auto bytes=utf8(text);
      if(directory.port!=(int)p || idx>=directory.groups.size() || bytes.find_first_not_of(" \r\n\t")==bytes.npos) {
        SetWindowTextW(status,L"先加载群列表、选择一个群，再输入消息");return 0;
      }
      auto& target=directory.groups[idx];
      auto preview=L"发送账号："+wide(directory.who)+L"\n群 ID："+wide(target.key)+L"\n群名："+wide(target.name)+L"\n\n"+text.substr(0,200)+(text.size()>200?L"…（仅预览前 200 字）":L"");
      if(MessageBoxW(h,preview.c_str(),L"确认向此群发送？",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES)
        start([idx,bytes](Outcome& out){bjx::sendText(directory,idx,bytes);out.sent=true;out.message=L"北极熊接口已受理，实际送达请在群内核对";},true);
    }
    return 0;
  }
  return DefWindowProcW(h,msg,wp,lp);
}
void show(HWND owner) {
  if(job.valid()) return;
  if(panel) {ShowWindow(panel,SW_SHOW);SetForegroundWindow(panel);return;}
  auto inst=GetModuleHandleW(nullptr);WNDCLASSW wc{};wc.hInstance=inst;wc.lpfnWndProc=procedure;wc.lpszClassName=L"ReceptionGroupSend";
  wc.hCursor=LoadCursor(nullptr,IDC_ARROW);wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1);RegisterClassW(&wc);
  auto px=[](int v){return (int)(v*scale);};
  RECT r{0,0,px(560),px(480)};DWORD style=WS_CAPTION|WS_SYSMENU|WS_POPUP;AdjustWindowRect(&r,style,FALSE);
  RECT parent;GetWindowRect(owner,&parent);
  panel=CreateWindowW(wc.lpszClassName,L"发送群消息  ·  北极熊",style,parent.left+(parent.right-parent.left-r.right+r.left)/2,parent.top+px(54),r.right-r.left,r.bottom-r.top,owner,nullptr,inst,nullptr);
  if(!panel) return;
  font=CreateFontW(-px(15),0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
  auto add=[&](int id,const wchar_t* cls,const wchar_t* title,DWORD flags,int x,int y,int w,int height){
    HWND c=CreateWindowExW(0,cls,title,WS_CHILD|WS_VISIBLE|flags,px(x),px(y),px(w),px(height),panel,(HMENU)(INT_PTR)id,inst,nullptr);
    SendMessageW(c,WM_SETFONT,(WPARAM)font,TRUE);return c;
  };
  add(0,L"STATIC",L"本机实例端口",0,22,25,114,24);
  int suggested=port?port:bjx::instancePort();
  portEdit=add(1,L"EDIT",suggested?std::to_wstring(suggested).c_str():L"",ES_NUMBER|WS_BORDER|WS_TABSTOP,139,20,112,30);
  add(6,L"BUTTON",L"验证并应用",WS_TABSTOP,260,17,112,36);
  add(2,L"BUTTON",L"加载群列表",WS_TABSTOP,382,17,155,36);
  add(0,L"STATIC",L"目标群（点击下方群名选择，不会自动发送）",0,22,62,515,23);
  combo=add(3,L"LISTBOX",L"",WS_BORDER|LBS_NOINTEGRALHEIGHT|WS_VSCROLL|WS_TABSTOP,22,88,515,103);
  add(0,L"STATIC",L"消息正文（仅发送给所选群）",0,22,200,480,25);
  body=add(4,L"EDIT",L"",WS_TABSTOP|WS_BORDER|ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN|WS_VSCROLL,22,227,515,130);
  SendMessageW(body,EM_SETLIMITTEXT,2000,0);
  status=add(0,L"STATIC",L"请核对端口，然后加载当前账号的群列表。",SS_NOPREFIX,22,369,515,52);
  add(5,L"BUTTON",L"核对并发送",WS_TABSTOP,382,426,155,38);
  ShowWindow(panel,SW_SHOW);SetFocus(portEdit);
}
void media(HWND owner,inbox::Item item,bool locate) {
  if(!item || job.valid()) return;
  auto id=item->at("id").get<uint64_t>();auto found=files.find(id);
  if(found==files.end()) {
    start([item,id,p=port](Outcome& out){
      out.id=id;int target=p?p:bjx::instancePort();
      if(!target) throw bjx::Failure{L"无法确定唯一实例，请在「发送群消息」填写企微管理中的 HTTP 端口并点击「验证并应用」"};
      out.file=bjx::download(target,item);
      if(out.file.extension()==L".zip") {
        try {
          auto copy=bjx::zipCopy(out.file);
          if(!copy.empty()) {out.file=copy;out.message=L"已保留原包，并生成 UTF8 文件名副本";}
        } catch(...) {out.message=L"已下载原包，未生成 UTF8 副本";}
      }
    },false,true);
    feedback=L"正在下载，请稍候";return;
  }
  auto file=found->second;
  if(GetFileAttributesW(file.c_str())==INVALID_FILE_ATTRIBUTES) {files.erase(found);feedback=L"文件已移动，请重新下载";return;}
  if(locate) {
    auto pidl=ILCreateFromPathW(file.c_str());
    if(!pidl || FAILED(SHOpenFolderAndSelectItems(pidl,0,nullptr,0))) feedback=L"无法定位文件";
    if(pidl) CoTaskMemFree(pidl);
  } else if(file.extension()==L".jpg" || file.extension()==L".mp4" || file.extension()==L".png" || file.extension()==L".txt" || file.extension()==L".pdf") {
    if((INT_PTR)ShellExecuteW(owner,L"open",file.c_str(),nullptr,nullptr,SW_SHOWNORMAL)<=32) feedback=L"请在下载目录中打开文件";
  } else media(owner,item,true);
}
} // namespace actions
