#include "xdecode_task.h"
#include "xdemux_task.h"
#include "xtools.h"
#include <cstdlib>

#define LIVE "rtsp://127.0.0.1:8554/live"
#define LIVE_HEVC "rtsp://127.0.0.1:8554/live_hevc"
#define LIVE_AV1 "rtsp://127.0.0.1:8554/live_av1"

int main(int argc, char *argv[]) {
  const char *urls[] = {LIVE, LIVE_HEVC, LIVE_AV1};
  XDemuxTask demux_task;

  bool opened = false;
  for (auto url : urls) {
    if (demux_task.Open(url)) {
      opened = true;
      break;
    }
  }
  if (!opened) {
    LOGFATAL("main: 所有RTSP地址都打不开");
    return -1;
  }

  // CopyVideoPara() 在"没有视频流"或"上下文未设置"时会返回空的
  // shared_ptr，原代码直接访问 para->para 就是空指针崩溃。
  // 注意：重连后参数可能变化，运行期由责任链的 OnParamChanged 事件处理。
  auto para = demux_task.CopyVideoPara();
  if (!para || !para->para) {
    LOGFATAL("main: 没有取到视频参数（该地址可能没有视频流）");
    return -1;
  }

  XDecodeTask decode_task;
  if (!decode_task.Open(para->para, demux_task.video_index()))
    return -1;

  // 解码器打开后，设定解封装的下一个责任链对象
  demux_task.set_next(&decode_task);

  demux_task.Start();
  decode_task.Start();
  // 按回车后主动停止并等待线程退出，避免栈对象析构时线程仍 joinable
  getchar();
  // 停止顺序：先停生产者（解封装），再停消费者（解码）。
  // 原顺序是先停解码：解码线程退出后，解封装线程还在往队列里灌包，
  // 这些包没人消费，只能一路丢到队列上限再被丢弃。
  demux_task.Stop();
  // 解链：责任链用的是裸指针，不解链的话下游对象一旦先销毁就是悬垂指针
  demux_task.set_next(nullptr);
  decode_task.Stop();

  return EXIT_SUCCESS;
}
