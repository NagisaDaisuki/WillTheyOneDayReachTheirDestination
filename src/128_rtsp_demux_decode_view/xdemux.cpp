#include "xdemux.h"
#include "xtools.h"
#include <sstream>
extern "C" {
#include <libavformat/avformat.h>
}

AVFormatContext *XDemux::Open(const char *url, int connect_timeout_ms) {
  // 自己分配上下文，才能在 avformat_open_input 之前
  // 挂上中断回调
  // 让连接阶段和 find_stream_info 阶段也受超时控制
  if (!url)
    return nullptr;
  if (connect_timeout_ms <= 0)
    connect_timeout_ms = 5000;

  // 设置连接超时时间
  time_out_ms_ = connect_timeout_ms;
  ResetTimeout();

  AVFormatContext *c = avformat_alloc_context();
  if (!c) {
    LOGERROR("XDemux::Open: avformat_alloc_context failed");
    return nullptr;
  }

  ApplyInterrupt(c);

  AVDictionary *opts = nullptr;
  // 传输媒体流为 tcp协议，默认udp
  av_dict_set(&opts, "rtsp_transport", "tcp", 0);
  // 连接超时
  std::string us = std::to_string((long long)connect_timeout_ms * 1000);
  av_dict_set(&opts, "stimeout", us.c_str(), 0);
  av_dict_set(&opts, "rw_timeout", us.c_str(), 0);

  // 打开解封装上下文
  auto re = avformat_open_input(&c, url, NULL, NULL);
  if (opts)
    av_dict_free(&opts);
  if (re != 0) {
    std::stringstream ss{};
    ss << "XDemux::Open: avformat_open_input failed: " << url;
    LOGERROR(ss.str());
    PrintErr(re);
    return nullptr;
  }

  // 获取媒体信息
  re = avformat_find_stream_info(c, NULL);
  if (re < 0) {
    LOGERROR("XDemux:Open: avformat_find_stream_info failed");
    PrintErr(re);
    avformat_close_input(&c);
    return nullptr;
  }

  // 打印输入封装信息
  av_dump_format(c, 0, url, 0); // 设定输出上下文 0

  return c;
}

int XDemux::Read(AVPacket *pkt) {
  if (!pkt)
    return XREAD_ERROR;

  std::unique_lock<std::mutex> lock(mux_);
  if (!c_)
    return XREAD_ERROR;

  auto re = av_read_frame(c_, pkt);

  // 无论成功还是失败都刷新计时
  // 失败时不刷新旧时间戳会导致下一次读取被立即判定超时
  last_time_ms_.store(NowMs(), std::memory_order_relaxed);

  // 读到结尾是正常情况，不能当错误报
  if (re == AVERROR_EOF || re == AVERROR(EAGAIN)) {
    return XREAD_AGAIN;
  }
  // 其他负值才是真正的读取错误
  if (re < 0) {
    // 记录上一次错误
    last_error_ = re;

    // 因为读取错误设置连接断开
    is_connected_ = false;

    if (re != AVERROR_EXIT)
      PrintErr(re);
    return XREAD_ERROR;
  }

  // 读取成功，记录上一次读取时间
  last_time_ms_.store(NowMs(), std::memory_order_relaxed);
  return XREAD_OK;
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
  return true;
}
