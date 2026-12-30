#pragma once

#include <string>
#include <vector>

// 企业微信版本适配档案。
// Hook 点地址、消息结构体偏移都随企微构建变化，全部收敛在本表内；
// collector、IPC/HTTP 协议与 Java 后台不随企微版本变化。
// 规则：未知版本直接拒绝启用 Hook；新档案启用前必须过全模块回归清单
// （连接、登录、收发文本/图片/语音/视频/文件、群与联系人、发送回执）。

namespace wecom {

struct Profile {
  const char* wecom_version;  // 精确构建版本，如 5.0.16.6016
  const char* module_name;    // Hook 所在模块，待真机侦察确认
  bool hooks_ready;           // Hook 点是否已定位并通过回归
  const char* note;
};

inline const std::vector<Profile>& Profiles() {
  static const std::vector<Profile> kProfiles = {
      // 当前最新版（2026-12-04 发布）。阶段 0 侦察中：先以诊断模式
      // 枚举模块并回传，定位收/发 Hook 点后再置 hooks_ready=true。
      {"5.0.16.6016", "", false, "diagnostic only, hooks not located yet"},
  };
  return kProfiles;
}

inline const Profile* FindProfile(const std::string& version) {
  for (const auto& p : Profiles()) {
    if (version == p.wecom_version) return &p;
  }
  return nullptr;
}

}  // namespace wecom
