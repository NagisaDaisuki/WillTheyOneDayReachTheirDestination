#include "xdecode_task.h"
#include "xdemux_task.h"
#include "xtools.h"
#include "xvideo_view.h"
#include <atomic>
#include <csignal> // 添加对SDL渲染窗口的退出信号捕捉
#include <cstdlib>

static std::atomic<bool> g_exit{false};
static void OnSignal(int) { g_exit.store(true, std::memory_order_relaxed); }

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

  // 初始化渲染
  auto view = XVideoView::Create();
  // view->Init(1280, 720); // 先用占位尺寸建窗口
  view->Init(para->para);

  XDecodeTask decode_task;
  if (!decode_task.Open(para->para, demux_task.video_index()))
    return -1;

  // 解码器打开后，设定解封装的下一个责任链对象
  demux_task.set_next(&decode_task);

  demux_task.Start();
  decode_task.Start();

  // for (;;) {
  //   auto f =
  //       decode_task.GetFrame(); // 在函数内分配的 frame空间需要调用者手动释放
  //   if (!f) {
  //     MSleep(1); // 等待帧获取
  //     continue;
  //   }
  //   view->DrawFrame(f);
  //   XFreeFrame(&f);
  // }

  // 捕获系统 Ctrl+C 信号后置 g_exit 为 true
  std::signal(SIGINT, OnSignal); // 注册信号机制
  while (!g_exit && !view->IsExit()) {
    auto f =
        decode_task.GetFrame(); // 在函数内分配的 frame空间需要调用者手动释放
    if (!f) {
      // 没有新帧就短暂让出 CPU：原来这里是空 continue，
      // 主线程会以每秒近千次的频率空转抢 GetFrame 的锁，白烧一个核
      // （实测 50%+ CPU），还会跟解码线程抢同一个 mutex。
      MSleep(1); // 等待帧获取 IsExit()的判断 1ms 节流
      continue;
    }
    view->DrawFrame(f);
    XFreeFrame(&f);
  }
  // 停止顺序：先停生产者（解封装），再停消费者（解码）。
  // 原顺序是先停解码：解码线程退出后，解封装线程还在往队列里灌包，
  // 这些包没人消费，只能一路丢到队列上限再被丢弃。
  demux_task.Stop();
  // 解链：责任链用的是裸指针，不解链的话下游对象一旦先销毁就是悬垂指针
  demux_task.set_next(nullptr);
  decode_task.Stop();
  view->Close(); // 最后再关闭渲染窗口
  delete view;

  return EXIT_SUCCESS;
}
