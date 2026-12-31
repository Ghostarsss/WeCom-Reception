// Native dashboard. All coordinates are device-independent pixels.
namespace ui {
using namespace Gdiplus;
constexpr ARGB ink=0xff192841, muted=0xff667790, accent=0xff335ee8, white=0xffffffff,
               paper=0xfff3f6fb, green=0xff098263, amber=0xffb46215, border=0xffe3e9f3;
float scale=1;
int page=0, hover=-1, scroll=0;
bool warnings=false, paused=false;
std::deque<Entry> rows;
std::vector<WeComProcess> processes;
std::wstring feedback;
ULONGLONG expires=0;
struct Button { RectF rect; int id; };
std::vector<Button> buttons;
std::wstring wide(const std::string& s) {
  int n=MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),nullptr,0);
  std::wstring out(n,L' ');
  if(n) MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),out.data(),n);
  return out;
}
void refresh() {
  processes=FindWeComProcesses();
  if(!paused) { std::lock_guard<std::mutex> lock(logMutex); rows=history; }
}
void box(Graphics& g,RectF r,float radius,ARGB c) {
  float d=radius*2;
  GraphicsPath path;
  path.AddArc(r.X,r.Y,d,d,180,90); path.AddArc(r.GetRight()-d,r.Y,d,d,270,90);
  path.AddArc(r.GetRight()-d,r.GetBottom()-d,d,d,0,90); path.AddArc(r.X,r.GetBottom()-d,d,d,90,90);
  path.CloseFigure(); SolidBrush brush(c); g.FillPath(&brush,&path);
}
void text(Graphics& g,const std::wstring& s,RectF r,float size,ARGB color,bool bold=false,bool center=false) {
  Font font(L"Microsoft YaHei UI",size,bold?FontStyleBold:FontStyleRegular,UnitPixel);
  SolidBrush b(color); StringFormat fmt;
  fmt.SetFormatFlags(StringFormatFlagsNoWrap); fmt.SetTrimming(StringTrimmingEllipsisCharacter);
  fmt.SetLineAlignment(StringAlignmentCenter); if(center) fmt.SetAlignment(StringAlignmentCenter);
  g.DrawString(s.c_str(),-1,&font,r,&fmt,&b);
}
void button(Graphics& g,int id,RectF r,const std::wstring& title,ARGB bg,ARGB fg) {
  buttons.push_back({r,id});
  box(g,r,8,bg);
  if(hover==id) box(g,r,8,0x20618bff);
  text(g,title,r,13,fg,true,true);
}
void dot(Graphics& g,float x,float y,float radius,ARGB c) {
  SolidBrush b(c); g.FillEllipse(&b,x-radius,y-radius,radius*2,radius*2);
}
void landscape(Graphics& g,float w) {
  // Layered twilight hills and a small signal beacon.
  GraphicsState saved=g.Save();
  g.SetClip(RectF(w-420,90,380,148));
  for(int i=0;i<4;i++) dot(g,w-148,155,30.f+i*17,0x1261dcff);
  dot(g,w-148,155,29,0xffb9f5ea);
  for(int i=0;i<21;i++) dot(g,w-380.f+(i*71)%324,101.f+(i*37)%65,i%4?1.f:1.7f,0x99c9e9ff);
  for(int i=0;i<3;i++) {
    float y=175.f+i*21;
    GraphicsPath p; p.StartFigure();
    p.AddBezier(w-420,238.f,w-317,y-75,w-269,y+62,w-185,y);
    p.AddBezier(w-185,y,w-112,y-50,w-92,y+20,w-40,y-17);
    p.AddLine(w-40,y-17,w-40,238.f); p.AddLine(w-40,238.f,w-420,238.f);
    ARGB colors[]={0xff4267bb,0xff315198,0xff243e78}; SolidBrush b(colors[i]);g.FillPath(&b,&p);
  }
  Pen line(0xffc2edff,2.f); float x=w-259;
  g.DrawLine(&line,x,158.f,x-9,207.f); g.DrawLine(&line,x,158.f,x+9,207.f);
  g.DrawLine(&line,x-5,188.f,x+5,188.f); dot(g,x,157,4,white);
  for(float r:{11.f,18.f}) for(float a:{-45.f,135.f}) g.DrawArc(&line,x-r,157-r,2*r,2*r,a,90.f);
  g.Restore(saved);
}
#include "action_view.inc"
#include "inbox_view.inc"
void draw(Graphics& g,float w,float h) {
  g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
  g.ScaleTransform(scale,scale);g.Clear(paper);buttons.clear();
  SolidBrush panel(white);g.FillRectangle(&panel,0.f,0.f,w,64.f);
  box(g,{30,15,34,34},10,accent);
  for(int i=0;i<3;i++) box(g,{38.f+7*i,27.f-3*i,4,11.f+3*i},2,white);
  text(g,L"WeCom Reception",{74,0,205,64},18,ink,true);
  for(int id:{0,10,1}) button(g,id,{id==0?274.f:id==10?378.f:482.f,14,96,36},id==0?L"服务概览":id==10?L"实时消息":L"运行日志",id==page?0xffeaf0ff:white,id==page?accent:muted);
  button(g,22,{w-232,14,96,36},L"会话存档",0xffeaf0ff,accent);
  button(g,19,{w-128,14,108,36},actions::job.valid()?L"处理中…":L"发送群消息",accent,white);
  if(page==10) drawInbox(g,w,h);
  else {
  float top=88;
  if(page==0) {
    bool connected; std::string version;
    { std::lock_guard<std::mutex> lock(g_state_mutex);connected=g_helper_state.value("connected",false);
      if(g_helper_state.contains("wecom_version") && g_helper_state["wecom_version"].is_string()) version=g_helper_state["wecom_version"].get<std::string>(); }
    box(g,{30,86,w-60,156},18,0xff203867); landscape(g,w);
    bool bridge=!platform::origin.empty();int state=platform::online.load();
    dot(g,60,116,4,(bridge?state>0:connected)?0xff69f2c4:0xffffc879);
    text(g,bridge?L"平台模式   /   仅接收本地授权群文本":L"本地收件箱可用   /   未启用企微自动收发",{72,101,350,30},13,0xffd3e3ff);
    text(g,bridge?(state>0?L"Java 消息平台已连接":state<0?L"平台连接异常":L"正在连接消息平台"):connected?L"客户端组件已连接":!g_cfg.inject?L"本地收件箱":processes.empty()?L"等待企业微信启动":L"等待组件连接",{54,132,390,48},27,white,true);
    button(g,2,{56,189,112,34},L"刷新状态",white,0xff234483);
    if(g_cfg.inject && !connected) button(g,3,{180,189,112,34},L"重新连接",0xff365389,white);
    float cw=(w-92)/3;
    int service=httpState.load(), cb=delivery.load();
    for(int i=0;i<3;i++) {
      float x=30+i*(cw+16); box(g,{x,260,cw,126},14,white);
      std::wstring title,value,desc; ARGB color=muted;
      if(i==0) {
        title=L"企业微信";value=processes.empty()?L"未运行":std::to_wstring(processes.size())+L" 个进程";
        if(!processes.empty()) { color=green;if(version.empty()) version=processes.front().version; }
        desc=version.empty()?L"暂无版本信息":L"版本  "+wide(version);
      } else if(i==1) {
        title=L"本地接口";value=service>0?L"监听中":service<0?L"启动失败":L"启动中";
        color=service>0?green:amber;desc=L"127.0.0.1:"+std::to_wstring(g_cfg.http_port);
        button(g,4,{x+cw-102,273,88,29},L"复制令牌",0xffedf2ff,accent);
      } else if(bridge) {
        title=L"采集范围";value=std::to_wstring(platform::groupCount.load())+L" 个群";
        desc=L"由平台配置 · 未启用代发";color=state>0?green:amber;
      } else {
        title=L"事件回调";value=g_cfg.callback_url.empty()?L"未配置":cb>0?L"已送达":cb<0?L"投递异常":L"等待事件";
        color=cb>0?green:cb<0?amber:muted;
        desc=g_cfg.callback_url.empty()?L"未指定回调地址":L"最近一次投递状态";
      }
      text(g,title,{x+17,274,cw-120,26},14,muted,true);
      dot(g,x+24,326,5,color);text(g,value,{x+37,306,cw-47,40},21,ink,true);
      text(g,desc,{x+17,345,cw-28,30},13,muted);
    }
    top=404;
  }
  box(g,{30,top,w-60,h-top-24},14,white);
  text(g,page?L"运行日志":L"最近动态",{49,top+9,150,42},17,ink,true);
  if(page) {
    button(g,6,{w-349,top+14,94,32},warnings?L"显示全部":L"只看异常",paper,accent);
    button(g,7,{w-245,top+14,92,32},paused?L"继续更新":L"暂停更新",paper,accent);
    button(g,8,{w-143,top+14,94,32},L"清空记录",paper,muted);
  } else button(g,1,{w-150,top+13,100,32},L"全部日志  →",white,accent);
  float y=top+60;
  std::vector<const Entry*> list;
  for(auto& e:rows) if(!page || !warnings || e.warning) list.push_back(&e);
  int capacity=std::max(1,int((h-34-y)/39));
  scroll=page?std::clamp(scroll,0,std::max(0,(int)list.size()-capacity)):0;
  if(list.empty()) text(g,L"暂无记录",{42,y,w-84,42},14,muted,false,true);
  for(int i=scroll;i<(int)list.size() && i<scroll+capacity;i++,y+=39) {
    auto& e=*list[i]; SolidBrush rule(border);g.FillRectangle(&rule,50.f,y,w-100,1.f);
    text(g,wide(e.time),{49,y,88,39},13,muted);
    box(g,{140,y+8,49,23},6,e.warning?0xfffff1dd:0xffeaf5f2);
    text(g,e.warning?L"注意":L"信息",{140,y+8,49,23},12,e.warning?amber:green,true,true);
    text(g,wide(e.text),{203,y,w-255,39},14,ink);
  }
  if(page && (int)list.size()>capacity) {
    float track=h-top-94;
    box(g,{w-42,top+60+track*scroll/list.size(),4,track*capacity/list.size()},2,0xffbac8dc);
  }
  }
  if(GetTickCount64()<expires) {
    box(g,{w/2-118,h-84,236,42},10,ink);text(g,feedback,{w/2-118,h-84,236,42},14,white,false,true);
  }
}
bool copyText(HWND hwnd,const std::wstring& token) {
  size_t bytes=(token.size()+1)*sizeof(wchar_t);
  HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE,bytes);if(!mem) return false;
  void* ptr=GlobalLock(mem);if(!ptr){GlobalFree(mem);return false;}
  memcpy(ptr,token.c_str(),bytes); GlobalUnlock(mem);
  bool ok=false;
  if(OpenClipboard(hwnd)) { ok=EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,mem);CloseClipboard(); }
  if(!ok) GlobalFree(mem);return ok;
}
int hit(LPARAM lp) {
  for(auto& b:buttons) if(b.rect.Contains(short(LOWORD(lp))/scale,short(HIWORD(lp))/scale)) return b.id;
  return -1;
}
LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
  switch(msg) {
    case WM_GETMINMAXINFO: reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize={LONG(820*scale),LONG(610*scale)};return 0;
    case WM_ERASEBKGND:return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps; HDC dc=BeginPaint(hwnd,&ps);RECT r;GetClientRect(hwnd,&r);
      if(r.right && r.bottom) {
        Bitmap buffer(r.right,r.bottom,PixelFormat32bppPARGB);
        { Graphics frame(&buffer);draw(frame,r.right/scale,r.bottom/scale); }
        Graphics screen(dc);screen.DrawImage(&buffer,0,0);
      }
      EndPaint(hwnd,&ps);return 0;
    }
    case WM_TIMER: actions::poll(hwnd);if(!IsIconic(hwnd)){refresh();InvalidateRect(hwnd,nullptr,FALSE);}return 0;
    case WM_MOUSEMOVE: {
      int next=hit(lp);SetCursor(LoadCursor(nullptr,next<0?IDC_ARROW:IDC_HAND));
      if(next!=hover){hover=next;InvalidateRect(hwnd,nullptr,FALSE);}return 0;
    }
    case WM_MOUSEWHEEL: {
      int steps=GET_WHEEL_DELTA_WPARAM(wp)/WHEEL_DELTA;
      if(page==10) {
        POINT cursor{short(LOWORD(lp)),short(HIWORD(lp))};ScreenToClient(hwnd,&cursor);
        if(cursor.x/scale<divider) {firstRow-=steps*2;if(!selected) bodyOffset=0;}
        else {if(!selected && !displayed.empty()) selected=displayed.front();bodyOffset-=steps*60;}
      } else if(page==1) scroll-=steps*3;
      InvalidateRect(hwnd,nullptr,FALSE);return 0;
    }
    case WM_LBUTTONUP: {
      feedback.clear();
      int action=hit(lp);
      if(action>=100 && action-100<(int)displayed.size()) {
        auto item=displayed[action-100];selected=selected==item?nullptr:item;bodyOffset=0;
      }
      switch(action) {
        case 0: page=0;paused=false;scroll=0;break;
        case 1: page=1;scroll=0;break;
        case 2: feedback=L"状态已刷新";break;
        case 3: if(g_cfg.inject){std::thread(InjectAll).detach();feedback=L"正在尝试重新连接";}break;
        case 4: feedback=copyText(hwnd,wide(g_cfg.token))?L"令牌已复制到剪贴板":L"复制失败，请重试";break;
        case 10: page=10;paused=false;break;
        case 11: case 12: case 13: filter=action-11;selected.reset();firstRow=bodyOffset=0;break;
        case 14: frozen=!frozen;break;
        case 22: {
          wchar_t path[MAX_PATH]{};
          auto len=GetModuleFileNameW(nullptr,path,MAX_PATH);
          std::wstring exe(path,len);
          exe=exe.substr(0,exe.find_last_of(L"\\")+1)+L"WeCom-Archive.exe";
          if(!len || len>=MAX_PATH || reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd,L"open",exe.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
            MessageBoxW(hwnd,L"请将发行包中的 WeCom-Archive.exe 放在采集器同一目录，也可以直接双击它。",L"会话存档",MB_ICONINFORMATION);
          break;
        }
        case 19: actions::show(hwnd);break;
        case 20: case 21: actions::media(hwnd,selected?selected:displayed.empty()?nullptr:displayed.front(),action==21);break;
        case 18: {
          if(httpState!=1) {feedback=L"本地接口未启动";break;}
          auto url=bjx::enable();
          feedback=url.empty()?L"回调凭据不可用":copyText(hwnd,wide(url))?L"已复制本机回调地址":L"复制失败，请重试";
          break;
        }
        case 15: {
          json result;
          inbox::add({{"msg_id",RandomToken().substr(0,12)},{"conversation_type",filter==2?"direct":"group"},
                      {"conversation_id","sample"},{"conversation_name",filter==2?"示例联系人":"示例交流群"},
                      {"sender_id","example"},{"sender_name","示例用户"},{"msg_type","text"},
                      {"content","你好，这是一条本地示例消息。\n你可以在这里查看完整正文、复制内容，或筛选群聊和私聊。"}},"sample",result);
          frozen=false;selected.reset();firstRow=bodyOffset=0;break;
        }
        case 16: if(MessageBoxW(hwnd,L"清空本地全部消息（包括未显示的分类）？不会删除企业微信中的消息。",L"清空消息",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES) {
          inbox::clear();visibleMessages.clear();displayed.clear();selected.reset();firstRow=bodyOffset=0;
        }break;
        case 17: if(selected || !displayed.empty()) {
          auto content=field(*(selected?selected:displayed.front()),"content");
          feedback=content.empty()?L"没有文本正文":copyText(hwnd,content)?L"正文已复制":L"复制失败";
        }break;
        case 6: warnings=!warnings;scroll=0;break;
        case 7: paused=!paused;break;
        case 8: { std::lock_guard<std::mutex> lock(logMutex);history.clear();rows.clear();scroll=0;break; }
      }
      if(!feedback.empty()) expires=GetTickCount64()+2000;
      refresh();InvalidateRect(hwnd,nullptr,FALSE);return 0;
    }
    case WM_DESTROY: g_running=false;if(actions::font) DeleteObject(actions::font);PostQuitMessage(0);return 0;
  }
  return DefWindowProcW(hwnd,msg,wp,lp);
}
} // namespace ui

int RunGui() {
  SetProcessDPIAware();
  HRESULT apartment=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
  Gdiplus::GdiplusStartupInput input;ULONG_PTR token=0;
  if(Gdiplus::GdiplusStartup(&token,&input,nullptr)!=Gdiplus::Ok) return 1;
  RECT area{};SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
  int sw=area.right-area.left,sh=area.bottom-area.top;
  HDC dc=GetDC(nullptr);ui::scale=std::min({GetDeviceCaps(dc,LOGPIXELSX)/96.f,sw/830.f,sh/620.f});ReleaseDC(nullptr,dc);
  WNDCLASSW wc{};wc.lpfnWndProc=ui::proc;wc.hInstance=GetModuleHandleW(nullptr);
  wc.hCursor=LoadCursor(nullptr,IDC_ARROW);wc.lpszClassName=L"ReceptionDashboard";wc.style=CS_HREDRAW|CS_VREDRAW;
  RegisterClassW(&wc);ui::refresh();
  int w=std::min(sw,int(1000*ui::scale)),h=std::min(sh,int(760*ui::scale));
  HWND hwnd=CreateWindowW(wc.lpszClassName,L"WeCom Reception  ·  企业微信接收器",WS_OVERLAPPEDWINDOW,
      area.left+(sw-w)/2,area.top+(sh-h)/2,w,h,nullptr,nullptr,wc.hInstance,nullptr);
  if(hwnd){SetTimer(hwnd,1,1000,nullptr);ShowWindow(hwnd,SW_SHOW);UpdateWindow(hwnd);
    MSG msg;while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}}
  if(ui::actions::job.valid()) ui::actions::job.wait();
  if(SUCCEEDED(apartment)) CoUninitialize();
  Gdiplus::GdiplusShutdown(token);return hwnd?0:1;
}
