#ifndef _ADMIN_CONTROLLER_H_
#define _ADMIN_CONTROLLER_H_

#include <chrono>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "admin_auth.h"
#include "device_db_manager.h"
#include "presence_manager.h"
#include "transmission_manager.h"

class NotificationService;
class SessionRecovery;

struct AdminHttpRequest {
  std::string method;
  std::string resource;
  std::string body;
  std::string cookie;
  std::string csrf_token;
  std::string content_type;
  std::string source_address;  // Client IP (TCP peer or trusted-proxy forwarded).
  // 浏览器侧是否为 HTTPS：内置 TLS，或受信代理声明 X-Forwarded-Proto: https。
  // 决定会话 Cookie 是否带 Secure；明文 HTTP 下带 Secure 会导致浏览器拒收。
  bool secure_transport = true;
};

struct AdminHttpResponse {
  int status = 200;
  std::string content_type;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

class AdminController {
 public:
  AdminController(
      AdminAuth* auth, PresenceManager* presence,
      std::shared_ptr<TransmissionManager> transmission, DeviceDBManager* db,
      std::function<void(const std::string&, nlohmann::json)> send_to_user,
      std::chrono::milliseconds stats_ttl = std::chrono::milliseconds(0));

  static bool IsAdminRoute(const std::string& resource);
  static std::string ExtractDisconnectTransmissionId(
      const std::string& resource);

  AdminHttpResponse Handle(const AdminHttpRequest& request);
  void SetDeviceDataCleanupCallback(std::function<void(const std::string&)> fn) {
    device_data_cleanup_ = std::move(fn);
  }
  void InvalidateStatsCache() { stats_cache_ = nullptr; }
  void SetNotificationService(NotificationService* notifications) {
    notifications_ = notifications;
  }
  nlohmann::json GetPublicStats() const { return BuildStats(); }
  void SetSessionRecovery(SessionRecovery* recovery) { recovery_ = recovery; }
  void SetAuthLimiter(std::shared_ptr<DeviceAuthLimiter> limiter) { auth_limiter_ = std::move(limiter); }

 private:
  AdminHttpResponse HandleAdminPage();
  AdminHttpResponse HandleLogin(const AdminHttpRequest& request);
  AdminHttpResponse HandleLogout(const AdminHttpRequest& request);
  AdminHttpResponse HandleStats(const AdminHttpRequest& request);
  AdminHttpResponse HandleOverview(const AdminHttpRequest& request);
  AdminHttpResponse HandleAdminAsset(const AdminHttpRequest& request);
  AdminHttpResponse HandleDisconnect(const AdminHttpRequest& request);
  AdminHttpResponse HandleDeviceData(const AdminHttpRequest& request);
  AdminHttpResponse HandleRiskControl(const AdminHttpRequest& request);
  AdminHttpResponse HandleAccounts(const AdminHttpRequest& request);

  bool IsAuthorized(const AdminHttpRequest& request);
  nlohmann::json BuildStats() const;
  nlohmann::json BuildAdminStats() const;
  AdminHttpResponse JsonResponse(int status, const nlohmann::json& body) const;
  AdminHttpResponse HtmlResponse(int status, const std::string& body) const;
  AdminHttpResponse ErrorResponse(int status, const std::string& error) const;

  std::chrono::milliseconds stats_ttl_;
  mutable std::chrono::steady_clock::time_point stats_cached_at_{};
  mutable nlohmann::json stats_cache_;

  AdminAuth* auth_ = nullptr;
  PresenceManager* presence_ = nullptr;
  std::shared_ptr<TransmissionManager> transmission_;
  DeviceDBManager* db_ = nullptr;
  std::function<void(const std::string&, nlohmann::json)> send_to_user_;
  std::function<void(const std::string&)> device_data_cleanup_;
  NotificationService* notifications_ = nullptr;
  SessionRecovery* recovery_ = nullptr;
  std::shared_ptr<DeviceAuthLimiter> auth_limiter_;
};

#endif  // _ADMIN_CONTROLLER_H_
