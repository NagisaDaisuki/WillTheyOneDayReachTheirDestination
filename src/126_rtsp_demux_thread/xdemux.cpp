#include "xdemux.h"
#include "xtools.h"
#include <atomic>
extern "C" {
#include <libavformat/avformat.h>
}

AVFormatContext *XDemux::Open(const char *url) {
  // 自己分配上下文，才能在 avformat_open_input 之前
  // 挂上中断回调
  // 让连接阶段和 find_stream_info 阶段也受超时控制

  AVFormatContext *c = avformat_alloc_context();
  if (!c)
    return nullptr;

  AttachInterrupt(c);
  last_time_ms_.store(NowMs(), std::memory_order_relaxed);

  // 打开解封装上下文
  auto re = avformat_open_input(&c, url, NULL, NULL);
  BERR(re);

  // 获取媒体信息
  re = avformat_find_stream_info(c, NULL);
  BERR(re);

  // 打印输入封装信息
  av_dump_format(c, 0, url, 0); // 设定输出上下文 0

  return c;
}

bool XDemux::Read(AVPacket *pkt) {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_)
    return false;

  auto re = av_read_frame(c_, pkt);

  // 无论成功还是失败都刷新计时
  // 失败时不刷新旧时间戳会导致下一次读取被立即判定超时
  last_time_ms_.store(NowMs(), std::memory_order_relaxed);

  // 读到结尾是正常情况，不能当错误报
  if (re == AVERROR_EOF) {
    eof_ = true;
    return false;
  }
  // 其他负值才是真正的读取错误
  if (re < 0) {
    PrintErr(re);
    return false;
  }
  eof_ = false;
  return true;
}

bool XDemux::Seek(long long pts, int stream_index) {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_)
    return false;
  auto re = av_seek_frame(c_, stream_index, pts,
                          AVSEEK_FLAG_FRAME | AVSEEK_FLAG_BACKWARD);
  // 刷新计时
  last_time_ms_.store(NowMs(), std::memory_order_relaxed);

  BERR(re);

  eof_ = false; // seek 后重新判断结尾
  return true;
}
