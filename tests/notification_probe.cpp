// Standalone, short-lived metadata check. Never prints or saves notification text.
#define NOMINMAX
#include <windows.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <winrt/Windows.UI.Notifications.h>
#include <iostream>
#include <set>
#include <cwctype>
using namespace winrt;
using namespace Windows::UI::Notifications;
using namespace Windows::UI::Notifications::Management;

bool matches(std::wstring name) {
  for(auto& c:name) c=std::towlower(c);
  return name.find(L"企业微信")!=name.npos || name.find(L"wxwork")!=name.npos ||
         name.find(L"wecom")!=name.npos || name.find(L"wework")!=name.npos;
}
int main(int argc,char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  bool once=argc==2 && std::string(argv[1])=="--once";
  try {
    init_apartment();
    auto listener=UserNotificationListener::Current();
    if(listener.GetAccessStatus()!=UserNotificationListenerAccessStatus::Allowed) {
      std::cout<<"没有通知访问权限，本次未读取。\n";
    } else {
      std::set<std::pair<uint32_t,int64_t>> seen;
      int fresh=0, withText=0, unknown=0;
      auto start=GetTickCount64();
      bool baseline=true;
      do {
        if(listener.GetAccessStatus()!=UserNotificationListenerAccessStatus::Allowed) throw hresult_access_denied();
        auto list=listener.GetNotificationsAsync(NotificationKinds::Toast).get();
        for(auto const& n:list) {
          if(!seen.emplace(n.Id(),n.CreationTime().time_since_epoch().count()).second) continue;
          try {
            auto app=n.AppInfo();
            if(!app) {++unknown;continue;}
            bool identified=false, match=false;
            try {auto id=app.AppUserModelId();identified=!id.empty();match=matches(id.c_str());} catch(hresult_error const&) {}
            try {auto display=app.DisplayInfo();if(display){auto label=display.DisplayName();identified=identified || !label.empty();match=match || matches(label.c_str());}} catch(hresult_error const&) {}
            if(!identified) {++unknown;continue;}
            if(!match) continue;
            if(baseline) {++fresh;continue;}
            ++fresh;
            auto visual=n.Notification().Visual();
            auto binding=visual?visual.GetBinding(L"ToastGeneric"):nullptr;
            auto count=binding?binding.GetTextElements().Size():0;
            if(count>=2) ++withText;
            std::cout<<"发现疑似企微新通知，文本元素数："<<count<<std::endl;
          } catch(hresult_error const&) {++unknown;}
        }
        if(baseline) {
          std::cout<<"当前系统通知："<<list.Size()<<"，匹配企微："<<fresh<<"，无法识别："<<unknown<<std::endl;
          if(once) return 0;
          baseline=false;fresh=0;unknown=0;
          std::cout<<"开始检测 90 秒。请让其他人在未静音的测试群发一条文字，保持企业微信最小化。\n只统计来源与文本元素数，不记录正文。"<<std::endl;
        }
        Sleep(500);
      } while(GetTickCount64()-start<90000);
      std::cout<<"检测结束。新增疑似企微通知："<<fresh<<"，含至少两个文本元素："<<withText<<"，无法识别："<<unknown<<"。\n";
    }
  } catch(hresult_error const& e) {std::cout<<"访问通知失败：0x"<<std::hex<<static_cast<unsigned>(e.code().value)<<"\n";if(once)return 2;}
  if(!once){std::cout<<"按回车结束。"<<std::flush;std::cin.get();}
  return 0;
}
