// Inside namespace ui. Row selection uses the immutable inbox id, not its changing index.
std::deque<inbox::Item> visibleMessages;
std::vector<inbox::Item> displayed;
inbox::Item selected;
int filter=0, firstRow=0, bodyOffset=0;
float divider=0;
bool frozen=false;
std::wstring field(const json& m,const char* name,const char* fallback=nullptr) {
  auto& s=m.at(name).get_ref<const std::string&>();
  return wide(s.empty() && fallback ? m.at(fallback).get_ref<const std::string&>() : s);
}
std::wstring messageTime(const json& m) {
  auto t=m.at("timestamp").get<int64_t>(); std::tm local{}; wchar_t stamp[32]{};
  if(!_localtime64_s(&local,&t)) wcsftime(stamp,32,L"%m-%d  %H:%M:%S",&local);
  return stamp;
}
void drawInbox(Graphics& g,float w,float h) {
  if(!frozen) visibleMessages=inbox::snapshot();
  std::vector<inbox::Item> list;
  for(auto& item:visibleMessages) {
    bool group=item->at("conversation_type")=="group";
    if(!filter || (filter==1)==group) list.push_back(item);
  }
  if(std::find(list.begin(),list.end(),selected)==list.end()) {selected.reset();bodyOffset=0;}
  box(g,{30,84,w-60,60},13,white);
  text(g,L"本地消息  "+std::to_wstring(list.size()),{48,84,160,60},17,ink,true);
  const wchar_t* names[]={L"全部",L"群聊",L"私聊"};
  for(int i=0;i<3;i++) button(g,11+i,{210.f+i*70,97,64,34},names[i],filter==i?0xffeaf0ff:white,filter==i?accent:muted);
  button(g,14,{w-340,97,96,34},frozen?L"恢复更新":L"暂停更新",paper,accent);
  button(g,18,{w-236,97,94,34},L"复制回调",0xffeaf0ff,accent);
  button(g,16,{w-134,97,88,34},L"清空消息",paper,muted);
  divider=std::clamp(w*.38f,316.f,450.f);
  box(g,{30,160,divider-38,h-184},14,white);
  float x=divider+8, rw=w-x-30;
  if(bjx::enabled()) text(g,L"回调新增 "+std::to_wstring(bjx::received.load())+L"  ·  格式异常 "+std::to_wstring(bjx::rejected.load()),{32,h-24,divider-40,23},12,muted);
  box(g,{x,160,rw,h-184},14,white);
  int count=std::max(1,int((h-204)/78));
  firstRow=std::clamp(firstRow,0,std::max(0,(int)list.size()-count));
  displayed.clear();
  auto focus=selected?selected:(list.empty()?nullptr:list[firstRow]);
  if(!focus) {
    text(g,L"暂无消息",{38,180,divider-54,60},15,muted,false,true);
    text(g,bjx::enabled()?L"已启用回调 · 当前列表为空":L"等待本地消息",{x,h/2-12,rw,40},20,ink,true,true);
    text(g,L"点击「复制回调」，将地址填入北极熊的原生回调设置。",{x,h/2+36,rw,30},13,muted,false,true);
    text(g,L"仅接收本机推送，不直接读取企微。",{x,h/2+65,rw,30},13,muted,false,true);
    button(g,15,{x+rw/2-55,h/2+108,110,34},L"插入示例",paper,accent);
    return;
  }
  for(int i=0;i<count && firstRow+i<(int)list.size();i++) {
    auto item=list[firstRow+i]; displayed.push_back(item);const auto& m=*item;
    float y=170.f+i*78;RectF r(38,y,divider-54,74);buttons.push_back({r,100+i});
    box(g,r,10,focus==item?0xffeaf0ff:hover==100+i?paper:white);
    bool group=m["conversation_type"]=="group";
    box(g,{49,y+13,40,23},6,group?0xffdbe6ff:0xffdaf5ee);
    text(g,group?L"群聊":L"私聊",{49,y+13,40,23},12,group?accent:green,true,true);
    text(g,field(m,"conversation_name","conversation_id"),{96,y+9,divider-185,30},14,ink,true);
    text(g,messageTime(m).substr(7,5),{divider-75,y+9,55,30},12,muted);
    auto preview=field(m,"content");if(preview.empty()) preview=L"["+field(m,"msg_type")+L"]";
    text(g,field(m,"sender_name","sender_id")+L"："+preview.substr(0,90),{50,y+38,divider-80,27},13,muted);
  }
  auto& m=*focus;
  text(g,field(m,"conversation_name","conversation_id"),{x+20,173,rw-148,36},19,ink,true);
  button(g,17,{x+rw-116,176,96,32},L"复制正文",paper,accent);
  text(g,field(m,"sender_name","sender_id")+L"   ·   "+messageTime(m),{x+20,211,rw-40,26},14,muted);
  std::wstring origin=m["source"]=="bjx"?L"北极熊回调":m["source"]=="sample"?L"示例消息":m["source"]=="local"?L"本地接口":L"组件事件";
  text(g,origin+L"   /   "+field(m,"msg_type")+L"   /   ID: "+field(m,"msg_id"),{x+20,240,rw-40,26},13,accent);
  RectF area(x+20,286,rw-44,h-342);
  if(m["source"]=="bjx" && (m["msg_type"]=="image" || m["msg_type"]=="video" || m["msg_type"]=="file")) {
    bool downloaded=actions::files.count(m["id"].get<uint64_t>())!=0;
    if(downloaded || m.contains("size")) {
      button(g,20,{x+20,280,116,36},actions::job.valid()?L"处理中…":downloaded?L"查看文件":L"下载附件",accent,white);
      if(downloaded) button(g,21,{x+144,280,104,36},L"所在文件夹",paper,accent);
      text(g,std::to_wstring(m.value("size",uint64_t(0)))+L" 字节",{x+255,280,rw-268,36},12,muted);
    } else text(g,L"缺少下载参数，请检查原始消息来源。",{x+20,280,rw-44,36},13,amber);
    area.Y+=56;area.Height-=56;
  }
  auto content=field(m,"content");if(content.empty()) content=L"["+field(m,"msg_type")+L"]";
  Font font(L"Microsoft YaHei UI",16,FontStyleRegular,UnitPixel);SolidBrush brush(ink);
  RectF bounds;StringFormat fmt;fmt.SetFormatFlags(StringFormatFlagsLineLimit);
  g.MeasureString(content.c_str(),-1,&font,RectF(0,0,area.Width,1500000),&fmt,&bounds);
  int limit=std::max(0,int(bounds.Height-area.Height+8));bodyOffset=std::clamp(bodyOffset,0,limit);
  auto save=g.Save();g.SetClip(area);
  g.DrawString(content.c_str(),-1,&font,RectF(area.X,area.Y-bodyOffset,area.Width,bounds.Height+40),&fmt,&brush);
  g.Restore(save);
  if(limit) box(g,{x+rw-12,area.Y+(area.Height-32)*bodyOffset/limit,4,32},2,0xffbac8dc);
  text(g,selected?L"已固定当前消息 · 再次点击取消固定":L"跟随列表 · 点击消息固定详情",{x+20,h-55,rw-34,25},12,muted);
}
