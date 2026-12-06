#include "xdemux_task.h"
#include "xtools.h"
#include <atomic>
#include <libavcodec/packet.h>
extern "C" {
#include <libavformat/avformat.h>
}

XDemuxTask::~XDemuxTask() { Stop(); }

bool XDemuxTask::Open(std::string url, int timeout_ms) {
  // 必须先设超时，然后再 Open
  // Open 内部会在 avformat_open_input 之前挂中断回调
  demux_.set_time_out_ms(timeout_ms);

  auto c = demux_.Open(url.c_str());
  if (!c)
    return false;

  demux_.set_c(c);
  return true;
}

void XDemuxTask::Main() {
  AVPacket *pkt = av_packet_alloc();
  if (!pkt)
    return;

  while (!is_exit_.load(std::memory_order_relaxed)) {
    if (!demux_.Read(pkt)) {
      // 读取失败（含超时），短暂等待后重试
      std::cout << "-" << std::flush;
      MSleep(1);
      continue;
    }
    MSleep(1);
  }
  av_packet_free(&pkt);
}
