#pragma once
#include "xmux.h"
#include "xtools.h"
#include <deque>

class XMuxTask : public XThread {
public:
  void Main() override;

  /// <summary>
  /// 打开封装文件
  /// </summary>
  /// <param name="url">输出地址</param>
  /// <param name="video_para">视频参数</param>
  /// <param name="video_time_base">视频时间基数</param>
  /// <param name="audio_para">音频参数</param>
  /// <param name="audio_time_base">音频时间基数</param>
  /// <param name="video_src_index">视频在解封装中的流索引</param>
  /// <param name="audio_src_index">音频在解封装中的流索引</param>
  /// <returns></returns>
  bool Open(const char *url, AVCodecParameters *video_para = nullptr,
            AVRational *video_time_base = nullptr,
            AVCodecParameters *audio_para = nullptr,
            AVRational *audio_time_base = nullptr, int video_src_index = 0,
            int audio_src_index = 1);

  // 接收数据（由解封装线程调用）
  void Do(AVPacket *pkt) override;

private:
  XMux xmux_;
  std::mutex mux_;
  XAVPacketList pkts_; // AVPacket 队列
};
