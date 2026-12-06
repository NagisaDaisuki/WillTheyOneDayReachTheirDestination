#include "xmux_task.h"
#include "xtools.h"

bool XMuxTask::Open(const char *url, AVCodecParameters *video_para,
                    AVRational *video_time_base, AVCodecParameters *audio_para,
                    AVRational *audio_time_base, int video_src_index,
                    int audio_src_index) {
  auto c = xmux_.Open(url, video_para, audio_para);
  if (!c)
    return false;
  xmux_.set_c(c);
  xmux_.set_src_video_time_base(video_time_base);
  xmux_.set_src_audio_time_base(audio_time_base);
  return true;
}

void XMuxTask::Do(AVPacket *pkt) {
  pkts_.Push(pkt);
  Next(pkt);
}

void XMuxTask::Main() {
  xmux_.WriteHeader(); // 写入头部信息
  while (!is_exit_) {
    std::unique_lock<std::mutex> lock(mux_);
    auto pkt = pkts_.Pop(); // 取到一帧数据
    if (!pkt) {
      MSleep(1);
      continue;
    }
    xmux_.Write(pkt);
    // 打印标志
    std::cout << "W" << std::flush;
    // 写入成功后释放 pkt内存，避免内存泄露
    av_packet_free(&pkt);
  }
  xmux_.WriteEnd();
  xmux_.set_c(nullptr); // 断开连接
}
