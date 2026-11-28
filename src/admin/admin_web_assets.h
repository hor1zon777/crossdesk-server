/*
 * 管理后台静态资源：构建时由 xmake 将 src/admin/web 下的文件内嵌进二进制
 * （生成文件 admin_web_assets.cpp），部署时无需再携带前端目录。
 */

#ifndef CROSSDESK_ADMIN_WEB_ASSETS_H
#define CROSSDESK_ADMIN_WEB_ASSETS_H

#include <cstddef>

struct EmbeddedAdminWebAsset {
  const char* name;
  const unsigned char* data;
  size_t size;
};

extern const EmbeddedAdminWebAsset kEmbeddedAdminWebAssets[];
extern const size_t kEmbeddedAdminWebAssetCount;

#endif
