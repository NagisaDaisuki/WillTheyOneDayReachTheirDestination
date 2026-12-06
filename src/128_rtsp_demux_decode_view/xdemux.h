#pragma once
#include "xformat.h"
#include <atomic>
// 读取结果
// 原来 XDemux::Read 只返回 bool，上层无法区分：
//   · AVERROR(EAGAIN) —— 只是这一刻没数据，连接是好的，应该等一会儿再读
//   · AVERROR_EOF / ECONNRESET / AVERROR_EXIT —— 连接真的断了，必须重连
// 分不清这两种情况，重连逻辑自然就是错的。这里用三态返回值把它们分开。
enum XReadResult {
  XREAD_ERROR = -1,
  XREAD_OK = 0,
  XREAD_AGAIN = 1,
};

//////////////////////////////////////////////////////////////
/// 媒体解封装类
//////////////////////////////////////////////////////////////
class XDemux : public XFormat {
public:
  //////////////////////////////////////////////////////////////
  /// <summary>
  /// 打开解封装
  /// </summary>
  /// <param name="url">解封装地址，支持rtsp</param>
  /// <param
  /// name="connect_timeout_ms">连接与探测阶段的超时（与"读超时"不同）</param>
  /// <returns>失败返回 nullptr, 成功返回对象空间（由调用者 set_c
  /// 接管）</returns>
  //////////////////////////////////////////////////////////////
  AVFormatContext *Open(const char *url, int connected_timeout_ms = 5000);

  //////////////////////////////////////////////////////////////
  /// <summary>
  /// 读取一帧数据
  /// </summary>
  /// <param name="pkt">输出数据</param>
  /// <returns>XREAD_OK / XREAD_AGAIN / XREAD_ERROR</returns>
  //////////////////////////////////////////////////////////////
  int Read(AVPacket *pkt);

  //////////////////////////////////////////////////////////////
  /// <summary>
  /// seek 输入媒体文件 移动到指定pts关键帧位置 向后关键帧
  /// </summary>
  /// <param name="pts">指定pts关键帧时间戳</param>
  /// <param name="stream_index">指定流索引</param>
  /// <returns>执行成功返回true</returns>
  //////////////////////////////////////////////////////////////
  bool Seek(long long pts, int stream_index);

  /// 最近一次读失败的错误码，便于日志里看清楚到底为什么断
  int last_error() const { return last_error_.load(std::memory_order_relaxed); }

protected:
  std::atomic<int> last_error_{0};
};
