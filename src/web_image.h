#pragma once
#include "app.h"
#include <cstdint>
#include <string>
#include <vector>

namespace fdrag {

// 占位条目 -> 真实图片文件的替换关系（realPath 为空表示下载失败，需移除占位条目）
struct WebImageReplacement {
    std::wstring placeholder;
    std::wstring realPath;
};

// 后台下载/编码完成后的结果，由 UI 线程消费并删除
struct WebImageResult {
    std::vector<std::wstring> paths;
    std::vector<WebImageReplacement> replacements; // 即时占位条目替换
    std::wstring fallbackText; // 全部失败时降级保存的文本（通常是图片 URL）
};

// DragEnter 阶段快速判定数据对象是否含网页图片格式（不读取大块数据）
bool HasWebImageFormat(IDataObject* obj);

// Drop 阶段同步抓取 URL / 位图快照并投递后台任务；返回 true 表示已接管本次拖放
bool HandleWebImageDrop(IDataObject* obj);

// UI 线程处理后台结果（加入暂存区），并释放 result
void OnWebImageResult(WebImageResult* result);

// 启动时清理上次异常退出残留的"下载中"占位条目与文件
void CleanupPendingPlaceholders();

// 图片缓存（%LOCALAPPDATA%\YoinkForWindows\Images）统计与清理
struct ImageCacheStats {
    ULONGLONG totalBytes = 0;      // 目录总大小
    ULONGLONG cleanableBytes = 0;  // 未被当前暂存区引用的文件大小
    int totalFiles = 0;
    int cleanableFiles = 0;
};
ImageCacheStats GetImageCacheStats();
int ClearImageCache(); // 删除未被暂存区引用的缓存文件，返回成功删除的文件数

// 程序退出时停止后台下载线程
void StopWebImageLoader();

} // namespace fdrag
